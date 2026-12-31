// The Library's look: see libraryview.h.
#include "libraryview.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <ctime>
#include <map>
#include <memory>

#if defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace shell::libview {
namespace {

using ps4ui::Canvas;
using ps4ui::Color;
using ps4ui::Image;
using ps4ui::rgb;
using ps4ui::Weight;

constexpr int W = 1920, H = 1080;
constexpr int BIG_W = 238, BIG_H = 357;  // the chosen tile
const Color TEXT = rgb(0xffffff), TEXT2 = rgb(0xc3cad6), TEXT3 = rgb(0x8d96a6), ACCENT = rgb(0x4cc2ff);

struct Motion {
    double last = 0, opened = -10, launched = -10, chosen = -10;
    bool first = true;                  // (nothing drawn since it opened: everything starts at its place)
    float scroll = 0;                   // the row at the top, on its way
    std::vector<float> grow;            // each tile: 0 as the others, 1 the chosen one
    float ring_x = 0, ring_y = 0, ring = 0;   // the frame's middle (y without the scroll), how much of it shows
    float bar_x = 0, bar_w = 0, bar = 0;      // the light behind the chosen button
    float dim = 0;                      // while a program starts
    float titles = 1;                   // the chosen game's title: 0 just changed, 1 there
    std::string title_key;
    std::map<std::string, double> came; // when each tile's picture came
    std::shared_ptr<const Image> back;  // the picture behind it all, ...
    Image back_was;                     // ... what it was before, ...
    float back_in = 1;                  // ... and how far it is there
    std::string back_key;
    bool moving = false;
    double line_drawn = 0;
};
Motion &m = *new Motion;

// Towards to: most of the way in 1/speed seconds, there once it is as near as near
bool approach(float &x, float to, float dt, float speed, float near) {
    if (std::fabs(to - x) <= near) {
        x = to;
        return false;
    }
    x += (to - x) * (1 - std::exp(-dt * speed));
    return true;
}

float ease(float t) {  // fast, then slower
    t = 1 - std::clamp(t, 0.f, 1.f);
    return 1 - t * t * t;
}

uint8_t alpha_of(float a) { return static_cast<uint8_t>(std::clamp(a, 0.f, 1.f) * 255 + 0.5f); }

Color faded(Color c, float a) {
    c.a = static_cast<uint8_t>(c.a * std::clamp(a, 0.f, 1.f) + 0.5f);
    return c;
}

// to = a and b mixed, f (0 to 256) of b; all opaque
void mix(uint32_t *to, const uint32_t *a, const uint32_t *b, size_t n, int f) {
    size_t i = 0;
#if defined(__SSE2__)
    const __m128i zero = _mm_setzero_si128(), vb = _mm_set1_epi16(static_cast<short>(f)), va = _mm_set1_epi16(static_cast<short>(256 - f));
    for (; i + 4 <= n; i += 4) {
        const __m128i pa = _mm_loadu_si128(reinterpret_cast<const __m128i *>(a + i)), pb = _mm_loadu_si128(reinterpret_cast<const __m128i *>(b + i));
        const __m128i low = _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(_mm_unpacklo_epi8(pa, zero), va), _mm_mullo_epi16(_mm_unpacklo_epi8(pb, zero), vb)), 8);
        const __m128i high = _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(_mm_unpackhi_epi8(pa, zero), va), _mm_mullo_epi16(_mm_unpackhi_epi8(pb, zero), vb)), 8);
        _mm_storeu_si128(reinterpret_cast<__m128i *>(to + i), _mm_packus_epi16(low, high));
    }
#endif
    for (; i < n; i++) {
        uint32_t p = 0;
        for (int k = 0; k < 32; k += 8)
            p |= ((((a[i] >> k) & 0xff) * (256 - f) + ((b[i] >> k) & 0xff) * f) >> 8) << k;
        to[i] = p;
    }
}

// Behind the grid when no game gives a picture
const std::shared_ptr<const Image> &plain_back() {
    static const std::shared_ptr<const Image> plain = [] {
        Canvas c(W, H);
        c.clear_gradient(rgb(0x1b2536), rgb(0x06080c));
        return std::make_shared<const Image>(c.snapshot());
    }();
    return plain;
}

void back_to(const std::shared_ptr<const Image> &next, bool motion) {
    if (next == m.back)
        return;
    if (motion && m.back) {
        if (m.back_in < 1 && !m.back_was.empty()) {  // (on the way to another one: from where it is)
            const int f = static_cast<int>(m.back_in * 256);
            ps4ui::parallel_rows(0, H, static_cast<size_t>(W) * H, [&](int a, int b) {
                uint32_t *const row = &m.back_was.pixels[static_cast<size_t>(a) * W];
                mix(row, row, &m.back->pixels[static_cast<size_t>(a) * W], static_cast<size_t>(b - a) * W, f);
            });
        } else {
            m.back_was = *m.back;
        }
        m.back_in = 0;
    }
    m.back = next;
}

// The frame around the chosen tile: a line of light with a glow around it, on nothing. Margin of the glow: 30
constexpr int RING_MARGIN = 30;
const Image &ring_sprite() {
    static const Image sprite = [] {
        Image s;
        constexpr float RW = BIG_W + 10, RH = BIG_H + 10, R = 17;
        s.width = BIG_W + 10 + 2 * RING_MARGIN, s.height = BIG_H + 10 + 2 * RING_MARGIN;
        s.pixels.resize(static_cast<size_t>(s.width) * s.height);
        for (int y = 0; y < s.height; y++)
            for (int x = 0; x < s.width; x++) {
                const float px = std::fabs(x + 0.5f - s.width / 2.f) - RW / 2 + R, py = std::fabs(y + 0.5f - s.height / 2.f) - RH / 2 + R;
                const float d = std::hypot(std::max(px, 0.f), std::max(py, 0.f)) + std::min(std::max(px, py), 0.f) - R;
                const float line = std::clamp(0.5f - d, 0.f, 1.f) * std::clamp(d + 3.5f, 0.f, 1.f);
                const float glow = d > 0 ? 0.42f * std::exp(-d * d / 160) * std::clamp((RING_MARGIN - d) / 8, 0.f, 1.f) : 0.f;
                const float a = line + (1 - line) * glow;
                // (white where it is the line, the accent's blue around it)
                const auto part = [&](uint8_t c) { return static_cast<uint32_t>(line * 255 + (1 - line) * glow * c + 0.5f); };
                s.pixels[static_cast<size_t>(y) * s.width + x] = part(ACCENT.r) | (part(ACCENT.g) << 8) | (part(ACCENT.b) << 16) |
                                                                (static_cast<uint32_t>(a * 255 + 0.5f) << 24);
            }
        return s;
    }();
    return sprite;
}

// A tile whose picture isn't made yet
const Image &blank_tile() {
    static const Image sprite = [] {
        Canvas c(TILE_W, TILE_H);  // (its corners: from two backgrounds, as the canvas has no transparency)
        Image s;
        s.width = TILE_W, s.height = TILE_H;
        c.fill_rect(0, 0, TILE_W, TILE_H, rgb(0x000000));
        c.fill_round_rect(0, 0, TILE_W, TILE_H, 12, rgb(0xffffff));
        s.pixels.resize(static_cast<size_t>(TILE_W) * TILE_H);
        for (size_t i = 0; i < s.pixels.size(); i++) {
            const uint32_t a = (c.data()[i] & 0xff) * 26 / 255;
            s.pixels[i] = a | (a << 8) | (a << 16) | (a << 24);
        }
        return s;
    }();
    return sprite;
}

struct Place {
    float cx, cy;   // the tile's middle
    float show;     // 0 to 1: coming in, or gone under the title at the top
};

Place place_of(int i, double t, bool motion) {
    const float row = static_cast<float>(i / COLS) - m.scroll;
    Place p;
    p.cx = LEFT + (i % COLS) * (TILE_W + GAP) + TILE_W / 2.f;
    p.cy = TOP + row * ROW_H + TILE_H / 2.f;
    p.show = std::clamp(1 + row * 1.7f, 0.f, 1.f);
    if (motion) {
        const float wait = 0.035f * (i % COLS) + 0.07f * std::max(0.f, row);
        const float in = ease(static_cast<float>(t - m.opened - wait) / 0.38f);
        p.show *= in;
        p.cy += (1 - in) * 46;
    }
    return p;
}

double opening_ends() { return m.opened + 0.38 + 0.035 * (COLS - 1) + 0.07 * 2; }

constexpr int PILL_W = 620, PILL_H = 84, PILL_X = (W - PILL_W) / 2, PILL_Y = H - HINTS_H - 34 - PILL_H;
const Color PILL = rgb(0x161c27);

void starting_line(Canvas &c, double t) {
    const int x = PILL_X + 28, w = PILL_W - 56, y = PILL_Y + PILL_H - 22;
    c.fill_rect(x, y - 1, w, 6, PILL);
    c.fill_round_rect(x, y, w, 4, 2, rgb(0x2b3445));
    const float at = static_cast<float>(std::fmod(t, 1.5) / 1.5), from = at * 1.35f - 0.35f;  // (comes in at the left, goes at the right)
    const int a = x + static_cast<int>(std::clamp(from, 0.f, 1.f) * w), b = x + static_cast<int>(std::clamp(from + 0.35f, 0.f, 1.f) * w);
    if (b - a > 4)
        c.fill_round_rect(a, y, b - a, 4, 2, ACCENT);
}

double drawn_at = 0;  // (the time of the last step: draw() shows that)

} // namespace

std::string played_text(long long played, long long now) {
    if (played <= 0)
        return {};
    std::time_t then = static_cast<std::time_t>(played), today = static_cast<std::time_t>(now);
    std::tm a{}, b{};
    localtime_r(&then, &a);
    localtime_r(&today, &b);
    a.tm_hour = b.tm_hour = 12, a.tm_min = b.tm_min = a.tm_sec = b.tm_sec = 0;
    std::tm was = a;
    const long long days = (static_cast<long long>(std::mktime(&b)) - static_cast<long long>(std::mktime(&a)) + 43200) / 86400;
    if (days <= 0)
        return "Played today";
    if (days == 1)
        return "Played yesterday";
    if (days < 7)
        return "Played " + std::to_string(days) + " days ago";
    static const char *const months[] = {"January", "February", "March", "April", "May", "June", "July", "August", "September",
                                         "October", "November", "December"};
    return "Played " + std::to_string(was.tm_mday) + " " + months[was.tm_mon] + (was.tm_year == b.tm_year ? "" : " " + std::to_string(1900 + was.tm_year));
}

void over(Canvas &c, const Image &was, float f) {
    if (was.width != c.width() || was.height != c.height())
        return;
    const int part = static_cast<int>(std::clamp(f, 0.f, 1.f) * 256);
    const size_t w = static_cast<size_t>(was.width);
    ps4ui::parallel_rows(0, was.height, w * was.height, [&](int a, int b) {
        uint32_t *const row = c.data() + a * w;
        mix(row, &was.pixels[a * w], row, static_cast<size_t>(b - a) * w, part);
    });
}

Box button_box(const std::vector<Button> &buttons, int j) {
    int x = W - LEFT;
    for (int k = static_cast<int>(buttons.size()) - 1; k >= j; k--)
        x -= buttons[k].width + (k == j ? 0 : 14);
    return Box{x, 54, buttons[j].width, 50};
}

Box tile_box(int i) {
    return Box{LEFT + (i % COLS) * (TILE_W + GAP), static_cast<int>(std::lround(TOP + (i / COLS - m.scroll) * ROW_H)), TILE_W, TILE_H};
}

void open(double t) {
    m.opened = t;
    m.first = true;
    m.launched = -10;
}

void launched(double t) { m.launched = t; }

bool step(const State &s, double t) {
    const std::vector<LibraryItem> &items = *s.items;
    const int n = static_cast<int>(items.size());
    const bool on_tile = s.header < 0 && s.sel >= 0 && s.sel < n, at_once = m.first || !s.motion;
    const float dt = static_cast<float>(std::clamp(t - m.last, 0.0, 0.05));  // (at rest until now: one step)
    const bool was_moving = m.moving;
    bool moving = false;
    m.last = drawn_at = t;
    if (m.first)
        m.opened = t;  // (when it is first drawn: at the app's start that is a while after open())
    m.grow.resize(n, 0.f);

    const float row = static_cast<float>(s.top_row);
    if (at_once || std::fabs(row - m.scroll) > 6)
        m.scroll = at_once ? row : row + (m.scroll > row ? 6.f : -6.f);
    moving |= approach(m.scroll, row, dt, 14, 0.002f);
    for (int i = 0; i < n; i++) {
        const float to = on_tile && i == s.sel ? 1.f : 0.f;
        if (at_once)
            m.grow[i] = to;
        else
            moving |= approach(m.grow[i], to, dt, 18, 0.02f);
    }
    // the frame glides to the chosen tile; away, it comes up where the tile is
    const float to_x = LEFT + (s.sel % COLS) * (TILE_W + GAP) + TILE_W / 2.f, to_y = static_cast<float>(s.sel / COLS) * ROW_H;
    if (on_tile && (at_once || m.ring < 0.05f))
        m.ring_x = to_x, m.ring_y = to_y;
    if (at_once)
        m.ring = on_tile ? 1.f : 0.f;
    if (on_tile) {
        moving |= approach(m.ring_x, to_x, dt, 30, 0.4f);
        moving |= approach(m.ring_y, to_y, dt, 14, 0.4f);  // (as fast as the rows: it stays where it is while they pass)
    }
    moving |= approach(m.ring, on_tile ? 1.f : 0.f, dt, 20, 0.02f);
    if (s.header >= 0 && s.header < static_cast<int>(s.buttons.size())) {
        const Box b = button_box(s.buttons, s.header);
        if (at_once || m.bar < 0.05f)
            m.bar_x = static_cast<float>(b.x), m.bar_w = static_cast<float>(b.w);
        moving |= approach(m.bar_x, static_cast<float>(b.x), dt, 22, 0.4f);
        moving |= approach(m.bar_w, static_cast<float>(b.w), dt, 22, 0.4f);
    }
    if (at_once)
        m.bar = s.header >= 0 ? 1.f : 0.f;
    moving |= approach(m.bar, s.header >= 0 ? 1.f : 0.f, dt, 20, 0.02f);
    if (at_once)
        m.dim = s.starting.empty() ? 0.f : 1.f;
    moving |= approach(m.dim, s.starting.empty() ? 0.f : 1.f, dt, 9, 0.01f);

    // the chosen game's title, and a little later (the D-pad held goes past many) the picture behind it all
    const std::string key = on_tile ? items[s.sel].key + "|" + items[s.sel].title : m.title_key;
    if (key != m.title_key || at_once) {
        m.titles = at_once ? 1.f : 0.f;
        m.title_key = key;
        m.chosen = at_once ? t - 1 : t;
    }
    moving |= approach(m.titles, 1, dt, 14, 0.02f);
    if (n == 0) {
        back_to(plain_back(), !at_once);
    } else if (on_tile && t - m.chosen < 0.16) {
        moving = true;  // (not asked for yet)
    } else if (on_tile) {
        if (const std::shared_ptr<const Image> back = library_backdrop(items[s.sel], s.icon_of))
            back_to(back->empty() ? plain_back() : back, s.motion && !m.first);
    }
    if (!m.back)
        back_to(plain_back(), false);
    if (!s.motion)
        m.back_in = 1;
    if (m.back_in < 1) {
        m.back_in = std::min(1.f, m.back_in + dt / 0.45f);
        moving = true;
    } else if (!m.back_was.empty()) {
        m.back_was = Image{};  // (8 MiB)
    }

    // tiles coming in, their pictures as they come, the pulse of the one started
    if (s.motion && t < opening_ends())
        moving = true;
    if (s.motion && t - m.launched < 0.4)
        moving = true;
    for (auto it = m.came.begin(); it != m.came.end();) {
        if (s.motion && t - it->second < 0.25)
            moving = true;
        ++it;
    }
    if (m.came.size() > 400)
        m.came.clear();
    m.first = false;
    m.moving = moving;
    return moving || was_moving;  // (the step that arrives is drawn too)
}

void draw(Canvas &c, const State &s) {
    const std::vector<LibraryItem> &items = *s.items;
    const int n = static_cast<int>(items.size());
    const double t = drawn_at;
    const bool on_tile = s.header < 0 && s.sel >= 0 && s.sel < n;
    if (static_cast<int>(m.grow.size()) < n)  // (step does it; a list that grew since then must not be read past its end)
        m.grow.resize(n, 0.f);

    // the picture behind
    const Image &back = m.back ? *m.back : *plain_back();
    const float through = m.back_in * m.back_in * (3 - 2 * m.back_in);
    const int f = m.back_was.empty() ? 256 : static_cast<int>(through * 256);
    ps4ui::parallel_rows(0, H, static_cast<size_t>(W) * H, [&](int a, int b) {
        const size_t at = static_cast<size_t>(a) * W, count = static_cast<size_t>(b - a) * W;
        if (f >= 256)
            std::memcpy(c.data() + at, &back.pixels[at], count * 4);
        else
            mix(c.data() + at, &m.back_was.pixels[at], &back.pixels[at], count, f);
    });

    // the top row
    c.text(LEFT, 88, "Library", 34, TEXT, Weight::Bold);
    c.text(LEFT + c.text_width("Library", 34, Weight::Bold) + 22, 87, s.count, 17, TEXT2);
    c.text(W - LEFT - c.text_width(s.clock, 20), 36, s.clock, 20, TEXT2);
    for (int j = 0; j < static_cast<int>(s.buttons.size()); j++) {
        const Box b = button_box(s.buttons, j);
        c.fill_round_rect(b.x, b.y, b.w, b.h, 25, rgb(0xffffff, 0x20));
    }
    if (m.bar > 0.01f)
        c.fill_round_rect(static_cast<int>(std::lround(m.bar_x)), 54, static_cast<int>(std::lround(m.bar_w)), 50, 25, faded(TEXT, m.bar));
    for (int j = 0; j < static_cast<int>(s.buttons.size()); j++) {
        const Box b = button_box(s.buttons, j);
        const bool on = s.header == j && m.bar > 0.5f;
        if (s.draw_icon)
            s.draw_icon(c, s.buttons[j].icon, b.x + 30.f, b.y + b.h / 2.f, 24);
        c.text(b.x + 52, b.y + 32, s.buttons[j].label, 18, on ? rgb(0x101418) : TEXT, on ? Weight::Bold : Weight::Regular);
    }

    // the chosen game: its title, what it is, when it was played
    if (n == 0) {
        c.text_centered(W / 2, 470, "No games or programs here yet", 34, TEXT, Weight::Bold);
        c.text_centered(W / 2, 520, "Steam's games show up once installed, programs once you have run them.", 19, TEXT2);
        c.text_centered(W / 2, 552, "To add one: Add a program (above), or in Files: Square on a program > Add to Library.", 19, TEXT2);
    } else if (s.sel >= 0 && s.sel < n) {
        const LibraryItem &it = items[s.sel];
        const float in = m.titles * (0.45f + 0.55f * m.ring);
        const int x = LEFT + static_cast<int>(std::lround((1 - m.titles) * 18));
        c.text(x + 2, 246 + 3, it.title, 56, rgb(0x000000, static_cast<uint8_t>(110 * in)), Weight::Bold, 1240);
        c.text(x, 246, it.title, 56, faded(TEXT, in), Weight::Bold, 1240);
        std::string line = it.detail;
        if (const std::string played = played_text(it.played, s.now); !played.empty())
            line += (line.empty() ? "" : "  \xc2\xb7  ") + played;
        c.text(x, 288, line, 20, faded(TEXT2, in), Weight::Regular, 1240);
    }

    // the grid, the chosen tile over the others
    const auto tile = [&](int i) {
        const LibraryItem &it = items[i];
        const Place p = place_of(i, t, s.motion);
        if (p.show <= 0.01f || p.cy - BIG_H / 2.f - 30 > H - HINTS_H)
            return;
        const float g = m.grow[i], pulse = i == s.sel && on_tile && s.motion && t - m.launched < 0.4
                                               ? 0.055f * std::sin(static_cast<float>((t - m.launched) / 0.4) * 3.14159f) : 0.f;
        const float scale = (1 + g * (static_cast<float>(BIG_W) / TILE_W - 1)) * (1 + pulse);
        const Image *const small = library_tile(it, TILE_W, TILE_H, s.icon_of);
        const Image *const big = i == s.sel && small ? library_tile(it, BIG_W, BIG_H, s.icon_of) : nullptr;
        float in = small ? 1.f : 0.f;
        if (!small) {
            m.came.erase(it.key);  // (its picture is being made, or made again: another cover came)
        } else {
            const auto [when, is_new] = m.came.try_emplace(it.key, t);
            in = s.motion ? std::clamp(static_cast<float>(t - when->second) / 0.25f, 0.f, 1.f) : 1.f;
            if (is_new && s.motion)
                m.moving = true;
        }
        if (in < 1)
            c.blit_scaled(blank_tile(), p.cx, p.cy, scale, alpha_of(p.show * (1 - in)));
        if (big && g > 0.5f)
            c.blit_scaled(*big, p.cx, p.cy, scale * TILE_W / BIG_W, alpha_of(p.show * in));
        else if (small)
            c.blit_scaled(*small, p.cx, p.cy, scale, alpha_of(p.show * in));
        // its title under it
        const int px = 16, room = TILE_W + GAP - 16;
        const Weight weight = g > 0.5f ? Weight::Bold : Weight::Regular;
        const int tw = std::min(c.text_width(it.title, px, weight), room);
        const int under = static_cast<int>(std::lround(p.cy + TILE_H / 2.f + 31 + g * 13));
        if (under < H - HINTS_H + 14)
            c.text(static_cast<int>(p.cx) - tw / 2, under, it.title, px, faded(g > 0.5f ? TEXT : TEXT2, p.show), weight, room);
    };
    for (int i = std::max(0, static_cast<int>(m.scroll) - 1) * COLS; i < std::min(n, (static_cast<int>(m.scroll) + 4) * COLS); i++)
        if (i != s.sel)
            tile(i);
    if (s.sel >= 0 && s.sel < n) {
        const float open = s.motion ? place_of(s.sel, t, true).show : 1.f;
        if (m.ring > 0.02f) {
            const float pulse = s.motion && t - m.launched < 0.4 ? 0.055f * std::sin(static_cast<float>((t - m.launched) / 0.4) * 3.14159f) : 0.f;
            const float cy = TOP + TILE_H / 2.f + m.ring_y - m.scroll * ROW_H + (place_of(s.sel, t, s.motion).cy - place_of(s.sel, t, false).cy);
            c.blit_scaled(ring_sprite(), m.ring_x, cy, 1 + pulse, alpha_of(m.ring * open * (on_tile ? 1.f : m.ring)));
        }
        tile(s.sel);
    }

    // a program on its way: the rest darker, its name, a line that moves
    if (m.dim > 0.01f) {
        c.fill_rect(0, 0, W, H, rgb(0x04060a, alpha_of(m.dim * 0.52f)));
        if (on_tile && !s.starting.empty())
            tile(s.sel);
        if (!s.starting.empty()) {
            c.fill_round_rect(PILL_X, PILL_Y, PILL_W, PILL_H, 18, faded(PILL, m.dim));
            const std::string text = "Starting " + s.starting;
            const int tw = std::min(c.text_width(text, 21, Weight::Bold), PILL_W - 56);
            c.text((W - tw) / 2, PILL_Y + 42, text, 21, faded(TEXT, m.dim), Weight::Bold, PILL_W - 56);
            if (m.dim >= 1)
                starting_line(c, t);
        }
    }

    // the buttons' hints
    c.fill_rect(0, H - HINTS_H, W, HINTS_H, rgb(0x05070b, 0xc4));
    c.fill_rect(0, H - HINTS_H, W, 1, rgb(0xffffff, 0x18));
    int x = LEFT;
    const int cy = H - HINTS_H / 2;
    const auto hint = [&](void (Canvas::*glyph)(float, float, float), const char *label) {
        (c.*glyph)(static_cast<float>(x + 14), static_cast<float>(cy), 14.f);
        x += 36;
        x += c.text(x, cy + 6, label, 17, TEXT2) + 34;
    };
    hint(&Canvas::cross_button, s.header >= 0 ? "Select" : "Play");
    hint(&Canvas::triangle_button, "Options");
    hint(&Canvas::circle_button, "Desktop");
    if (n > 2 * COLS)
        c.text(x, cy + 6, "L1 / R1  Page", 17, TEXT3);
    if (n > COLS) {  // where in the list it is
        const std::string at = std::to_string(s.sel + 1) + " / " + std::to_string(n);
        c.text(W - LEFT - c.text_width(at, 17), cy + 6, at, 17, TEXT3);
    }
}

bool draw_starting(Canvas &c, double t, Box &changed) {
    if (m.moving || m.dim < 1 || t - m.line_drawn < 0.05)
        return false;
    m.line_drawn = t;
    starting_line(c, t);
    changed = Box{PILL_X + 28, PILL_Y + PILL_H - 23, PILL_W - 56, 6};
    return true;
}

} // namespace shell::libview
