// Run from the repository root with clang++ -std=c++17 -fsanitize=address,undefined tests/components.cpp -o /tmp/components && /tmp/components
#define WINEPS4_APP "app/tricks"
#define WINEPS4_DATA "/nonexistent-wineps4-data"
#include "../shell/tricks.cpp"
#include "../shell/program_imports.h"
#include <cassert>

int main() {
    using namespace shell;
    auto catalog = tricks_catalog();
    assert(catalog.problems.empty());
    std::set<std::string> names;
    for (auto path : {"tests/hello.exe", "tests/hello32.exe"}) {
        assert(program_imports(path, names));
        assert(names.count("kernel32"));
    }
    assert(!program_imports("app/tricks/tricks.txt", names));
    char path[] = "/tmp/wineps4-pe-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    std::vector<unsigned char> image(1024);
    auto put = [&](unsigned pos, uint32_t v) { std::memcpy(image.data() + pos, &v, 4); };
    put(0, 0x5a4d);
    put(60, 64);
    put(64, 0x4550);
    put(70, 1);
    put(84, 240);
    put(88, 0x20b);
    put(196, 16);
    put(208, 0x1000);
    put(212, 40);
    put(304, 0x1040);
    put(308, 64);
    put(340, 0x1000);
    put(344, 512);
    put(348, 512);
    put(524, 0x1100);
    put(576, 1);
    put(580, 0x11ed);
    std::strcpy(reinterpret_cast<char *>(image.data() + 768), "VCRUNTIME140.dll");
    std::strcpy(reinterpret_cast<char *>(image.data() + 1005), "D3DCompiler_42.DLL");
    assert(write(fd, image.data(), image.size()) == 1024);
    assert(program_imports(path, names));
    assert(names.size() == 2);
    std::set<std::string> hits;
    for (const auto &t : catalog.tricks)
        if (!trick_imports(t, names).empty()) hits.insert(t.id);
    assert(hits.size() == 3 && hits.count("vcrun2022_dlls") && hits.count("vcrun2022") && hits.count("d3dcompiler_42"));
    put(208, 0xfffffff0);
    assert(pwrite(fd, image.data(), image.size(), 0) == 1024);
    assert(!program_imports(path, names));
    close(fd);
    unlink(path);
}
