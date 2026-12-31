// (v01.65) shell/areascale.h on a PC: against the desktop's blend of single pixels before it, at every Display Area the PS4
// offers and in parts, with a page that may not be read behind the picture; and the time of both. In WSL:
//   clang++ -std=c++17 -O2 -march=btver2 -Ishell tests/areascale.cpp -o /tmp/areascale && /tmp/areascale
#include <chrono>
#include <cstdio>
#include <cstdlib>

#include <sys/mman.h>

#include "areascale.h"

constexpr int W = 1920, H = 1080;

static uint32_t mix(uint32_t a, uint32_t b, uint32_t w) {
    const uint32_t rb = ((a & 0x00ff00ff) * (256 - w) + (b & 0x00ff00ff) * w) >> 8;
    const uint32_t ag = (((a >> 8) & 0x00ff00ff) * (256 - w) + ((b >> 8) & 0x00ff00ff) * w) >> 8;
    return (rb & 0x00ff00ff) | ((ag & 0x00ff00ff) << 8);
}
static void before(uint32_t *dst, const uint32_t *src, int ax, int ay, int aw, int ah) {
    for (int y = 0; y < ah; y++) {
        const int sy = std::clamp(static_cast<int>(((y + 0.5f) * H / ah - 0.5f) * 65536.f), 0, (H - 1) << 16);
        const int r0 = sy >> 16, r1 = std::min(r0 + 1, H - 1);
        for (int x = 0; x < aw; x++) {
            const int sx = std::clamp(static_cast<int>(((x + 0.5f) * W / aw - 0.5f) * 65536.f), 0, (W - 1) << 16);
            const int c0 = sx >> 16, c1 = std::min(c0 + 1, W - 1);
            dst[(ay + y) * W + ax + x] = mix(mix(src[r0 * W + c0], src[r0 * W + c1], (sx >> 8) & 0xff), mix(src[r1 * W + c0], src[r1 * W + c1], (sx >> 8) & 0xff), (sy >> 8) & 0xff) | 0xff000000u;
        }
    }
}
static double now() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

int main() {
    int failed = 0;
    const size_t bytes = static_cast<size_t>(W) * H * 4, whole = (bytes + 4095) & ~size_t{4095};
    char *map = static_cast<char *>(mmap(nullptr, whole + 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    mprotect(map + whole, 4096, PROT_NONE);
    uint32_t *src = reinterpret_cast<uint32_t *>(map + whole - bytes);  // (it ends where nothing may be read)
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            src[y * W + x] = 0xff000000u | (((x * 7 + y * 3) & 255)) | ((x ^ y) & 255) << 8 | ((std::rand() & 63) + (x / 10)) % 256 << 16;
    std::vector<uint32_t> a(W * H), b(W * H);
    double fast = 0, slow = 0;
    int rounds = 0;
    for (int percent = 80; percent <= 99; percent++) {
        const int w = (W * percent / 100) & ~1, h = (H * percent / 100) & ~1, x = (W - w) / 2, y = (H - h) / 2;
        shell::AreaScale s;
        s.set(W, H, x, y, w, h);
        std::fill(a.begin(), a.end(), 7u), std::fill(b.begin(), b.end(), 7u);
        double t = now();
        before(a.data(), src, x, y, w, h);
        slow += now() - t;
        t = now();
        s.rows(b.data(), W, src, x, x + w, y, y + h);
        fast += now() - t;
        rounds++;
        int most = 0;
        for (int i = 0; i < W * H; i++)
            for (int k = 0; k < 32; k += 8)
                most = std::max(most, std::abs(static_cast<int>((a[i] >> k) & 255) - static_cast<int>((b[i] >> k) & 255)));
        if (most > 6)
            failed++, std::printf("FAILED: %d %%: %d of 255 apart\n", percent, most);
        // in parts of every width, at any place: the same as whole
        std::vector<uint32_t> c = b;
        for (int k = 0; k < 400; k++) {
            const int x0 = x + std::rand() % w, y0 = y + std::rand() % h, x1 = std::min(x + w, x0 + 1 + std::rand() % 40), y1 = std::min(y + h, y0 + 1 + std::rand() % 9);
            for (int yy = y0; yy < y1; yy++)
                std::fill(&c[yy * W + x0], &c[yy * W + x1 - 1] + 1, 0u);
            s.rows(c.data(), W, src, x0, x1, y0, y1);
        }
        if (c != b)
            failed++, std::printf("FAILED: %d %%: a part isn't what the whole is\n", percent);
    }
    std::printf("a picture: %.2f ms, before %.2f ms (one thread)\n%s\n", fast / rounds, slow / rounds, failed ? "FAILED" : "ok");
    return failed != 0;
}
