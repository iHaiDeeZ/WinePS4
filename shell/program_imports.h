// Read the PE import names without loading Windows code. All file offsets and
// directory entries are untrusted. Only inspect the selected executable.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <vector>

namespace shell {
inline bool program_imports(const std::string &path, std::set<std::string> &names) {
    struct File {
        FILE *f;
        ~File() { if (f) std::fclose(f); }
    } file{std::fopen(path.c_str(), "rb")};
    if (!file.f || std::fseek(file.f, 0, SEEK_END))
        return false;
    const long length = std::ftell(file.f);
    if (length < 64)
        return false;
    auto read = [&](uint64_t pos, void *dst, size_t n) {
        return pos <= uint64_t(length) && n <= uint64_t(length) - pos &&
               !std::fseek(file.f, long(pos), SEEK_SET) && std::fread(dst, 1, n, file.f) == n;
    };
    using Byte = unsigned char;
    auto u16 = [](const Byte *p) { return unsigned(p[0]) | (unsigned(p[1]) << 8); };
    auto u32 = [&](const Byte *p) { return u16(p) | (u16(p + 2) << 16); };
    Byte header[64];
    if (!read(0, header, 64) || u16(header) != 0x5a4d)
        return false;
    const uint64_t pe = u32(header + 60);
    if (!read(pe, header, 24) || u32(header) != 0x4550)
        return false;
    const unsigned count = u16(header + 6), size = u16(header + 20);
    Byte opt[240];
    if (!count || count > 96 || size < 96 || !read(pe + 24, opt, std::min<size_t>(size, sizeof opt)))
        return false;
    const unsigned base = u16(opt) == 0x20b ? 112 : 96;
    if ((u16(opt) != 0x10b && u16(opt) != 0x20b) || size < base)
        return false;
    std::vector<Byte> sections(count * 40);
    if (!read(pe + 24 + size, sections.data(), sections.size()))
        return false;
    auto from_rva = [&](uint64_t rva, Byte *dst, size_t n) {
        for (unsigned i = 0; i < count; ++i) {
            const Byte *section = sections.data() + 40 * i;
            const uint64_t start = u32(section + 12), bytes = u32(section + 16);
            if (rva >= start && rva - start + n <= bytes)
                return read(uint64_t(u32(section + 20)) + rva - start, dst, n);
        }
        return false;
    };
    std::set<std::string> found;
    for (unsigned index : {1u, 13u}) { // normal and delay-load import descriptors
        if (index >= u32(opt + base - 4) || base + 8 * (index + 1) > size)
            continue;
        const Byte *dir = opt + base + index * 8;
        const uint64_t table = u32(dir);
        const unsigned stride = index == 1 ? 20 : 32;
        if (!table)
            continue;
        for (unsigned i = 0; i < std::min(512u, u32(dir + 4) / stride); ++i) {
            Byte entry[32];
            if (!from_rva(table + i * stride, entry, stride))
                return false;
            uint64_t name = u32(entry + (index == 1 ? 12 : 4));
            if (!name)
                break;
            if (index == 13 && !(u32(entry) & 1)) {
                if (base != 96 || name < u32(opt + 28))
                    continue;
                name -= u32(opt + 28);
            }
            Byte buf[128];
            size_t n = sizeof buf;
            if (!from_rva(name, buf, n)) {
                // The string can end in the last bytes of its section.
                for (n = 0; n < sizeof buf && from_rva(name + n, buf + n, 1); ++n)
                    if (!buf[n]) {
                        ++n;
                        break;
                    }
            }
            const auto end = std::find(buf, buf + n, 0);
            if (end == buf + n)
                continue;
            std::string dll(buf, end);
            for (char &c : dll)
                if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
            if (dll.size() > 4 && dll.compare(dll.size() - 4, 4, ".dll") == 0)
                found.insert(dll.substr(0, dll.size() - 4));
        }
    }
    names.swap(found);
    return true;
}
} // namespace shell
