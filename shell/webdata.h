// What the desktop's downloads read (v01.58: from d3dversions.cpp, shared with the updates): GitHub's answers in
// JSON, and SHA-256 for checksums. No system call here: a test on any PC includes it.
#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace shell {

// --- JSON ----------------------------------------------------------------------------------------------

struct Json {
    enum Type { Null, Bool, Number, String, Array, Object } type = Null;
    bool b = false;
    double n = 0;
    std::string s;
    std::vector<Json> a;
    std::vector<std::pair<std::string, Json>> o;

    const Json *get(const char *key) const {
        for (const auto &[k, v] : o)
            if (k == key)
                return &v;
        return nullptr;
    }
    std::string text(const char *key) const {
        const Json *v = get(key);
        return v && v->type == String ? v->s : std::string();
    }
};

struct JsonParser {
    const char *p, *end;

    void space() {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r'))
            p++;
    }
    static void utf8(std::string &out, unsigned int c) {
        if (c < 0x80) {
            out += static_cast<char>(c);
        } else if (c < 0x800) {
            out += static_cast<char>(0xc0 | (c >> 6));
            out += static_cast<char>(0x80 | (c & 0x3f));
        } else if (c < 0x10000) {
            out += static_cast<char>(0xe0 | (c >> 12));
            out += static_cast<char>(0x80 | ((c >> 6) & 0x3f));
            out += static_cast<char>(0x80 | (c & 0x3f));
        } else {
            out += static_cast<char>(0xf0 | (c >> 18));
            out += static_cast<char>(0x80 | ((c >> 12) & 0x3f));
            out += static_cast<char>(0x80 | ((c >> 6) & 0x3f));
            out += static_cast<char>(0x80 | (c & 0x3f));
        }
    }
    bool hex4(unsigned int &c) {
        if (end - p < 4)
            return false;
        c = 0;
        for (int k = 0; k < 4; k++, p++) {
            const char h = *p;
            c <<= 4;
            if (h >= '0' && h <= '9') c |= static_cast<unsigned int>(h - '0');
            else if (h >= 'a' && h <= 'f') c |= static_cast<unsigned int>(h - 'a' + 10);
            else if (h >= 'A' && h <= 'F') c |= static_cast<unsigned int>(h - 'A' + 10);
            else return false;
        }
        return true;
    }
    bool string(std::string &out) {
        if (p >= end || *p != '"')
            return false;
        p++;
        while (p < end && *p != '"') {
            if (*p != '\\') {
                out += *p++;
                continue;
            }
            if (++p >= end)
                return false;
            const char e = *p++;
            switch (e) {
            case 'n': out += '\n'; break;
            case 't': out += '\t'; break;
            case 'r': out += '\r'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'u': {
                unsigned int c;
                if (!hex4(c))
                    return false;
                if (c >= 0xd800 && c < 0xdc00 && end - p >= 6 && p[0] == '\\' && p[1] == 'u') {
                    p += 2;
                    unsigned int low;
                    if (!hex4(low))
                        return false;
                    c = low >= 0xdc00 && low < 0xe000 ? 0x10000 + ((c - 0xd800) << 10) + (low - 0xdc00) : 0xfffd;
                }
                if (c >= 0xd800 && c < 0xe000)  // (half of a pair, alone: no character)
                    c = 0xfffd;
                utf8(out, c);
                break;
            }
            default: out += e; break;  // (\" \\ \/)
            }
        }
        if (p >= end)
            return false;
        p++;
        return true;
    }
    bool value(Json &v, int depth) {
        if (depth > 64)
            return false;
        space();
        if (p >= end)
            return false;
        if (*p == '{') {
            v.type = Json::Object;
            p++;
            space();
            if (p < end && *p == '}')
                return ++p, true;
            for (;;) {
                std::string key;
                space();
                if (!string(key))
                    return false;
                space();
                if (p >= end || *p != ':')
                    return false;
                p++;
                v.o.emplace_back(std::move(key), Json{});
                if (!value(v.o.back().second, depth + 1))
                    return false;
                space();
                if (p < end && *p == ',') {
                    p++;
                    continue;
                }
                if (p < end && *p == '}')
                    return ++p, true;
                return false;
            }
        }
        if (*p == '[') {
            v.type = Json::Array;
            p++;
            space();
            if (p < end && *p == ']')
                return ++p, true;
            for (;;) {
                v.a.emplace_back();
                if (!value(v.a.back(), depth + 1))
                    return false;
                space();
                if (p < end && *p == ',') {
                    p++;
                    continue;
                }
                if (p < end && *p == ']')
                    return ++p, true;
                return false;
            }
        }
        if (*p == '"') {
            v.type = Json::String;
            return string(v.s);
        }
        if (end - p >= 4 && !std::strncmp(p, "true", 4)) {
            v.type = Json::Bool, v.b = true, p += 4;
            return true;
        }
        if (end - p >= 5 && !std::strncmp(p, "false", 5)) {
            v.type = Json::Bool, v.b = false, p += 5;
            return true;
        }
        if (end - p >= 4 && !std::strncmp(p, "null", 4)) {
            v.type = Json::Null, p += 4;
            return true;
        }
        const char *start = p;
        while (p < end && (std::isdigit(static_cast<unsigned char>(*p)) || *p == '-' || *p == '+' || *p == '.' || *p == 'e' || *p == 'E'))
            p++;
        if (p == start)
            return false;
        v.type = Json::Number;
        v.n = std::strtod(std::string(start, p).c_str(), nullptr);
        return true;
    }
};

inline bool parse_json(const std::string &text, Json &out) {
    JsonParser parser{text.data(), text.data() + text.size()};
    return parser.value(out, 0);
}

// --- SHA-256 (FIPS 180-4) ------------------------------------------------------------------------------

struct Sha256 {
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    unsigned char block[64];
    size_t used = 0;
    uint64_t bytes = 0;

    static uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

    void compress(const unsigned char *p) {
        static const uint32_t k[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
            0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
            0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
            0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
            0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
            0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
            0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
        uint32_t w[64], a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 16; i++)
            w[i] = uint32_t(p[i * 4]) << 24 | uint32_t(p[i * 4 + 1]) << 16 | uint32_t(p[i * 4 + 2]) << 8 | p[i * 4 + 3];
        for (int i = 16; i < 64; i++) {
            const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        for (int i = 0; i < 64; i++) {
            const uint32_t t1 = hh + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
            const uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            hh = g, g = f, f = e, e = d + t1, d = c, c = b, b = a, a = t1 + t2;
        }
        h[0] += a, h[1] += b, h[2] += c, h[3] += d, h[4] += e, h[5] += f, h[6] += g, h[7] += hh;
    }

    void add(const unsigned char *p, size_t n) {
        bytes += n;
        while (n) {
            const size_t take = std::min(n, sizeof(block) - used);
            std::memcpy(block + used, p, take);
            used += take, p += take, n -= take;
            if (used == sizeof(block)) {
                compress(block);
                used = 0;
            }
        }
    }

    std::string hex() {
        const uint64_t bits = bytes * 8;
        const unsigned char one = 0x80, zero = 0;
        add(&one, 1);
        while (used != 56)
            add(&zero, 1);
        unsigned char len[8];
        for (int i = 0; i < 8; i++)
            len[i] = static_cast<unsigned char>(bits >> (56 - 8 * i));
        add(len, 8);
        char out[65];
        for (int i = 0; i < 8; i++)
            std::snprintf(out + i * 8, 9, "%08x", h[i]);
        return out;
    }
};

} // namespace shell
