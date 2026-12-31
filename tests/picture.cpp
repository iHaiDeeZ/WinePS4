// (v01.65) Pictures when there is no memory for them, on a PC: load_picture says so and keeps nothing (a desktop that
// kept each try's frame and file ran out for good). In WSL, with the host FFmpeg of the build (its libraries as in
// tests/libraryview.cpp):
//   g++ -std=c++20 -O2 -Ishell -Ishell/compat -Ishell/third_party -I$F/include tests/picture.cpp shell/picture.cpp stb.o ... -o /tmp/picture
//   /tmp/picture big.jpg big.webp      (one that stb reads and one that FFmpeg does, of 20 megapixels or more)
#include <cstdio>
#include <cstdlib>
#include <new>

#include <dirent.h>
#include <malloc.h>

#include "picture.h"

static size_t limit = ~size_t(0);
void *operator new(size_t n) {
    void *p = n > limit ? nullptr : std::malloc(n);
    if (!p)
        throw std::bad_alloc();
    return p;
}
void operator delete(void *p) noexcept { std::free(p); }
void operator delete(void *p, size_t) noexcept { std::free(p); }

static double used() {
    const struct mallinfo2 m = mallinfo2();
    return static_cast<double>(m.uordblks + m.hblkhd) / 1048576.0;
}
static int files() {
    int n = 0;
    DIR *d = opendir("/proc/self/fd");
    while (readdir(d))
        n++;
    closedir(d);
    return n;
}

int main(int argc, char **argv) {
    int failed = argc < 2;
    for (int i = 1; i < argc; i++)
        for (const bool room : {true, false, true}) {
            limit = room ? ~size_t(0) : 20u << 20;
            double first = 0;
            int open = 0;
            for (int k = 0; k < 4; k++) {
                std::string why;
                bool ok;
                {
                    shell::Picture p;
                    ok = shell::load_picture(argv[i], p, why);
                    if (ok != room || (ok && p.pixels.size() != static_cast<size_t>(p.width) * p.height) || (!ok && why.empty()))
                        failed++, std::printf("FAILED: %s, %s: %s\n", argv[i], room ? "with memory" : "without", why.c_str());
                }
                if (!k)
                    first = used(), open = files();
            }
            if (used() > first + 1 || files() != open)
                failed++, std::printf("FAILED: %s, %s: %.1f MiB and %d files kept by three tries\n", argv[i],
                                      room ? "with memory" : "without", used() - first, files() - open);
        }
    std::puts(failed ? "FAILED" : "ok");
    return failed != 0;
}
