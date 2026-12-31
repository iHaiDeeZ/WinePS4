// (v01.65) The Library's view on a PC: its real code draws pictures of itself, from covers in a folder, and the time a
// frame takes. In WSL, with the host FFmpeg of the build:
//   F=~/wineps4-build/ffmpeg-host; g++ -std=c++20 -O2 -msse4.2 -DWINEPS4_HOST_TEST -DFMT_HEADER_ONLY -Ishell -Ishell/compat \
//     -Ishell/third_party -I$F/include tests/libraryview.cpp shell/libraryview.cpp shell/library.cpp shell/picture.cpp \
//     shell/exeicon.cpp shell/ps4_canvas.cpp -x c shell/stb_impl.c -x none $F/lib/libavformat.a $F/lib/libavcodec.a \
//     $F/lib/libswscale.a $F/lib/libswresample.a $F/lib/libavutil.a -lz -lpthread -o /tmp/libraryview
//   /tmp/libraryview <folder with NAME.jpg, NAME.background.jpg> <folder for the pictures> [fonts]
// It checks too: once everything is at its place no step asks for another picture; every tile gets one.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <thread>
#include <vector>

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#include "coverart.h"
#include "libraryview.h"

extern "C" void ps4_boot_trace(const char *) {}
extern "C" void ps4_kit_set_thread_priority(int) {}
namespace shell {  // (coverart.cpp's: nothing is asked for here)
std::string art_cover(const std::string &, const std::string &) { return {}; }
std::string art_background(const std::string &, const std::string &) { return {}; }
void art_want(std::vector<ArtWanted>) {}
} // namespace shell

using namespace shell;

static void write_png(const std::string &path, const ps4ui::Canvas &c) {
    std::vector<unsigned char> raw;
    for (int y = 0; y < c.height(); y++) {
        raw.push_back(0);
        const auto *row = reinterpret_cast<const unsigned char *>(c.data() + static_cast<size_t>(y) * c.width());
        for (int x = 0; x < c.width(); x++)
            raw.insert(raw.end(), row + 4 * x, row + 4 * x + 3);
    }
    uLongf size = compressBound(raw.size());
    std::vector<unsigned char> packed(size);
    compress2(packed.data(), &size, raw.data(), raw.size(), 3);
    FILE *f = std::fopen(path.c_str(), "wb");
    const auto chunk = [&](const char *type, const unsigned char *data, uint32_t n) {
        const auto be = [&](uint32_t v) { const unsigned char b[4] = {static_cast<unsigned char>(v >> 24), static_cast<unsigned char>(v >> 16), static_cast<unsigned char>(v >> 8), static_cast<unsigned char>(v)}; std::fwrite(b, 1, 4, f); };
        be(n);
        std::fwrite(type, 1, 4, f);
        std::fwrite(data, 1, n, f);
        be(static_cast<uint32_t>(crc32(crc32(0, reinterpret_cast<const Bytef *>(type), 4), data, n)));
    };
    std::fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
    const unsigned w = c.width(), h = c.height();
    const unsigned char head[13] = {0, 0, static_cast<unsigned char>(w >> 8), static_cast<unsigned char>(w), 0, 0, static_cast<unsigned char>(h >> 8), static_cast<unsigned char>(h), 8, 2, 0, 0, 0};
    chunk("IHDR", head, 13);
    chunk("IDAT", packed.data(), static_cast<uint32_t>(size));
    chunk("IEND", nullptr, 0);
    std::fclose(f);
}

static std::string no_icon(const LibraryItem &it) { return it.icon; }

int main(int argc, char **argv) {
    if (argc < 3)
        return std::puts("libraryview <covers> <out> [fonts]"), 2;
    if (argc > 3)
        ps4ui::set_vita_font_dir(argv[3]);
    const std::string from = argv[1], out = argv[2];
    std::vector<LibraryItem> items;
    std::vector<std::string> names;
    if (DIR *d = opendir(from.c_str())) {
        while (dirent *e = readdir(d))
            names.push_back(e->d_name);
        closedir(d);
    }
    std::sort(names.begin(), names.end());
    const long long now = std::time(nullptr);
    for (const std::string &n : names) {
        const size_t dot = n.rfind('.');
        const std::string end = dot == std::string::npos ? "" : n.substr(dot);
        if ((end != ".jpg" && end != ".png" && end != ".ico" && end != ".none") || n.find(".background.") != std::string::npos)
            continue;
        LibraryItem it;
        it.title = n.substr(0, dot);
        it.key = n;
        it.detail = items.size() % 3 ? "Steam" : "game.exe";
        it.played = items.size() == 4 ? 0 : now - static_cast<long long>(items.size() * items.size()) * 40000;
        if (end == ".ico")
            it.icon = from + "/" + n;
        else if (end != ".none")
            it.cover = from + "/" + n;
        if (!access((from + "/" + it.title + ".background.jpg").c_str(), R_OK))
            it.background = from + "/" + it.title + ".background.jpg";
        items.push_back(it);
    }
    std::printf("%zu items\n", items.size());
    libview::State s;
    s.items = &items;
    s.buttons = {{"Steam", 0, 150}, {"Add a program", 1, 236}, {"Desktop", 2, 170}};
    s.count = std::to_string(items.size()) + " games";
    s.clock = "21:45";
    s.now = now;
    s.icon_of = no_icon;
    s.motion = !std::getenv("STILL");
    ps4ui::Canvas c(1920, 1080);
    double t = 100, cost = 0, worst = 0;
    int drawn = 0, shot = 0, failed = 0;
    const auto run = [&](double seconds, const char *name, std::vector<double> at = {}) {
        const double start = t;
        int frames = 0;
        for (; t < start + seconds; t += 1 / 60.0) {
            const bool came = library_covers_changed();
            if (int(libview::step(s, t)) + came) {
                const auto a = std::chrono::steady_clock::now();
                libview::draw(c, s);
                const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a).count();
                cost += ms, worst = std::max(worst, ms), drawn++, frames++;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(s.motion ? 12 : 2));
            for (const double x : at)
                if (t - start <= x && x < t - start + 1 / 60.0)
                    write_png(out + "/" + std::to_string(++shot) + "-" + name + "-" + std::to_string(static_cast<int>(x * 1000)) + "ms.png", c);
        }
        write_png(out + "/" + std::to_string(++shot) + "-" + name + ".png", c);
        std::printf("%-10s %3d of %3d turns drawn\n", name, frames, static_cast<int>(seconds * 60));
    };
    const auto pictures = [&] {  // until the chosen one's background is made (another program may have the PC's cores)
        for (int k = 0; k < 2000 && !library_backdrop(items[s.sel], no_icon); k++)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        if (!library_backdrop(items[s.sel], no_icon))
            failed++, std::printf("FAILED: no background for %s\n", items[s.sel].title.c_str());
    };
    const auto rest = [&](const char *name) {  // at its place: nothing more to draw
        for (int k = 0; k < 120; k++, t += 1 / 60.0)
            if (int(libview::step(s, t)) + library_covers_changed())
                failed++, std::printf("FAILED: still moving at rest after %s (turn %d)\n", name, k);
    };
    {  // the first picture of all, before any step and with the animations off: closed the app until v01.65 was reviewed
        const bool motion = s.motion;
        s.motion = false;
        libview::open(t);
        libview::draw(c, s);
        s.motion = motion;
    }
    libview::open(t);
    run(1.6, "open", {0.12, 0.3});
    run(1.0, "rested");
    rest("open");
    s.sel = 1;
    run(1.2, "right", {0.05, 0.1, 0.35});
    s.sel = std::min<int>(3, static_cast<int>(items.size()) - 1);
    run(0.4, "right2");
    pictures();
    run(0.8, "right2", {0.2});
    if (items.size() > 7) {
        s.sel = 7, s.top_row = 1;
        run(0.6, "down", {0.06, 0.13});
        pictures();
        run(0.8, "down");
    }
    rest("down");
    s.header = 1;
    run(0.8, "header", {0.05});
    s.header = -1;
    s.sel = 0, s.top_row = 0;
    run(1.0, "back");
    rest("back");
    libview::launched(t);
    s.starting = items.empty() ? "" : items[0].title;
    run(1.0, "starting", {0.15});
    libview::Box box;
    int lines = 0;
    for (int k = 0; k < 60; k++, t += 1 / 60.0) {
        if (int(libview::step(s, t)) + library_covers_changed())
            failed++, std::puts("FAILED: moving while a program starts");
        lines += libview::draw_starting(c, t, box);
    }
    std::printf("the starting line: %d times in a second\n", lines);
    if (lines < 15 || lines > 21)
        failed++, std::puts("FAILED: its pace");
    write_png(out + "/" + std::to_string(++shot) + "-line.png", c);
    // the animations off: the picture right after a press is the one that stays (no later step asks for another)
    s.motion = false;
    s.starting.clear();
    const auto picture = [&] { return std::vector<uint32_t>(c.data(), c.data() + 1920 * 1080); };
    const auto settle = [&] {
        for (int k = 0; k < 400; k++, t += 1 / 60.0) {
            if (int(libview::step(s, t)) + library_covers_changed())
                k = std::min(k, 340);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    };
    for (const int press : {1, 0, -1}) {
        settle();
        if (press < 0)
            s.header = 1;
        else
            s.sel = std::min<int>(press, static_cast<int>(items.size()) - 1);
        libview::step(s, t += 1 / 60.0);
        libview::draw(c, s);
        const auto first = picture();
        if (libview::step(s, t += 1 / 60.0) && !library_covers_changed())
            std::puts("(one more step)");
        libview::draw(c, s);
        if (press <= 0 && first != picture())  // (1: its background may still be on its way)
            failed++, std::printf("FAILED: a press behind (%d)\n", press);
    }
    for (const LibraryItem &it : items)
        if (!library_tile(it, libview::TILE_W, libview::TILE_H, no_icon) && (&it - items.data()) < 12)
            failed++, std::printf("FAILED: no tile for %s\n", it.title.c_str());
    std::printf("%d pictures, %.2f ms each, the longest %.2f ms\n%s\n", drawn, cost / std::max(1, drawn), worst, failed ? "FAILED" : "ok");
    return failed != 0;
}
