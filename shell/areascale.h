// (v01.65) A picture made smaller for the screen's area (the PS4's Settings > Display Area Settings: 90 to 100 %), in SSSE3,
// which the PS4's Jaguar has: each row of the source is brought to the area's width once and kept, and each row of the
// screen is two of those blended. The one before went through three blends of single pixels for each of the 2 million
// (tests/areascale.cpp: this against that one). No desktop in here.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

#include <tmmintrin.h>

namespace shell {

struct AreaScale {
    int sw = 0, sh = 0;              // the picture
    int x = 0, y = 0, w = 0, h = 0;  // where it goes on the screen
    std::vector<int> from;           // for each column of the area: the left one of its two source pixels
    std::vector<uint8_t> weights;    // for each column: 4 pairs of (the left's part, the right's), of 64 (pmaddubsw takes signed ones)

    void set(int source_w, int source_h, int area_x, int area_y, int area_w, int area_h) {
        sw = source_w, sh = source_h, x = area_x, y = area_y, w = area_w, h = area_h;
        from.resize(w);
        weights.resize(static_cast<size_t>(w) * 8 + 16);
        for (int i = 0; i < w; i++) {
            int left, part;
            place(i, w, sw, left, part);
            from[i] = left;
            for (int k = 0; k < 8; k += 2)
                weights[i * 8 + k] = static_cast<uint8_t>(64 - part), weights[i * 8 + k + 1] = static_cast<uint8_t>(part);
        }
    }

    // The screen's pixels in columns [x0, x1) of rows [y0, y1) (screen_w pixels a row), all inside the area
    __attribute__((target("ssse3"))) void rows(uint32_t *screen, int screen_w, const uint32_t *source, int x0, int x1, int y0, int y1) const {
        const int n = x1 - x0, first = x0 - x;
        if (n <= 0 || y0 >= y1)
            return;
        thread_local std::vector<uint32_t> kept;
        const size_t stride = (static_cast<size_t>(n) + 7) & ~size_t{3};
        if (kept.size() < 2 * stride)
            kept.resize(2 * stride);
        uint32_t *row[2] = {kept.data(), kept.data() + stride};
        int have[2] = {-1, -1};
        const __m128i half = _mm_set1_epi16(32), opaque = _mm_set1_epi32(static_cast<int>(0xff000000u));
        for (int at = y0; at < y1; at++) {
            int top, part;
            place(at - y, h, sh, top, part);
            if (have[0] != top) {
                if (have[1] == top)
                    std::swap(row[0], row[1]), std::swap(have[0], have[1]);
                else
                    across(row[0], source + static_cast<size_t>(top) * sw, first, n), have[0] = top;
            }
            if (part && have[1] != top + 1)
                across(row[1], source + static_cast<size_t>(top + 1) * sw, first, n), have[1] = top + 1;
            uint32_t *const to = screen + static_cast<size_t>(at) * screen_w + x0;
            const uint32_t *const a = row[0], *const b = part ? row[1] : row[0];
            const __m128i parts = _mm_set1_epi16(static_cast<short>((64 - part) | (part << 8)));
            const auto blend = [&](int i) __attribute__((target("ssse3"))) {
                const __m128i pa = _mm_loadu_si128(reinterpret_cast<const __m128i *>(a + i)), pb = _mm_loadu_si128(reinterpret_cast<const __m128i *>(b + i));
                const __m128i low = _mm_srli_epi16(_mm_add_epi16(_mm_maddubs_epi16(_mm_unpacklo_epi8(pa, pb), parts), half), 6);
                const __m128i high = _mm_srli_epi16(_mm_add_epi16(_mm_maddubs_epi16(_mm_unpackhi_epi8(pa, pb), parts), half), 6);
                return _mm_or_si128(_mm_packus_epi16(low, high), opaque);
            };
            int i = 0;
            for (; i + 4 <= n; i += 4)
                _mm_storeu_si128(reinterpret_cast<__m128i *>(to + i), blend(i));
            if (i < n) {  // (the kept rows have room for four more)
                uint32_t last[4];
                _mm_storeu_si128(reinterpret_cast<__m128i *>(last), blend(i));
                std::memcpy(to + i, last, static_cast<size_t>(n - i) * 4);
            }
        }
        _mm_sfence();  // (the screen's memory is write-combined)
    }

  private:
    // the i-th of n places in a line of m: the first of its two neighbours, and the second's part of 64
    static void place(int i, int n, int m, int &left, int &part) {
        const int at = std::clamp(static_cast<int>(((i + 0.5f) * m / n - 0.5f) * 64.f + 0.5f), 0, (m - 1) << 6);
        left = at >> 6, part = at & 63;
        if (left >= m - 1 && m > 1)
            left = m - 2, part = 64;
    }

    __attribute__((target("ssse3"))) void across(uint32_t *to, const uint32_t *source, int first, int n) const {
        const __m128i pairs = _mm_setr_epi8(0, 4, 1, 5, 2, 6, 3, 7, 8, 12, 9, 13, 10, 14, 11, 15), half = _mm_set1_epi16(32);
        const auto two = [&](int i) __attribute__((target("ssse3"))) {  // (columns i and i + 1)
            const int second = std::min(i + 1, w - 1);
            __m128i p = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(source + from[i]));
            p = _mm_castps_si128(_mm_loadh_pi(_mm_castsi128_ps(p), reinterpret_cast<const __m64 *>(source + from[second])));
            const __m128i parts = _mm_loadu_si128(reinterpret_cast<const __m128i *>(&weights[static_cast<size_t>(i) * 8]));
            return _mm_srli_epi16(_mm_add_epi16(_mm_maddubs_epi16(_mm_shuffle_epi8(p, pairs), parts), half), 6);
        };
        for (int i = 0; i < n; i += 4) {
            const int c = first + i;
            const __m128i low = two(c), high = i + 2 < n ? two(c + 2) : low;
            _mm_storeu_si128(reinterpret_cast<__m128i *>(to + i), _mm_packus_epi16(low, high));
        }
    }
};

} // namespace shell
