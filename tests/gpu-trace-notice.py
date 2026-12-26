"""What the desktop says when a program starts with the GPU hang trace or the flight recorder on (v01.58), and that
"Profilers and logs off" and the games' pages have both. Run in WSL: python3 tests/gpu-trace-notice.py"""
import pathlib
import re
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
code = (ROOT / "shell/desktop.cpp").read_text()
start = code.index("std::string gpu_trace_notice(")
notice = code[start:code.index("\n}\n", start) + 3]
for table in ("DIAG_KEYS", "PAGE_TOGGLES"):
    keys = re.search(table + r"\[\] = \{(.*?)\};", code, re.S)[1]
    assert '"RADV_PS4_TRACE"' in keys and '"RADV_PS4_FLIGHT"' in keys, table
toggles = {m[1]: (m[2], m[3]) for m in re.finditer(r'"(RADV_PS4_TRACE|RADV_PS4_FLIGHT)", "(\w*)", "(\w*)"\},\n', code)}
assert toggles == {"RADV_PS4_TRACE": ("1", ""), "RADV_PS4_FLIGHT": ("1", "")}, toggles

test = """
#include "gameprofile.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
using namespace shell;
static std::map<std::string, std::string> general;
static GameProfile game;
static std::string env_get(const char *key) { return general.count(key) ? general[key] : ""; }
#define profile_load(program) (game)
""" + notice + """
#undef profile_load
static std::string said(std::map<std::string, std::string> all, std::vector<std::pair<std::string, std::string>> own,
                        const char *program = "/data/Games/GTAIV/GTAIV.exe") {
    general = all;
    game = GameProfile{};
    game.env = own;
    return gpu_trace_notice(program, "GTAIV.exe");
}
int main() {
    const std::string T = "RADV_PS4_TRACE", F = "RADV_PS4_FLIGHT";
    const std::string trace = "GPU hang trace is on: GTAIV.exe will run slower. ", flight = "GPU flight recorder is on: GTAIV.exe will run many times slower. ";
    const std::string all = "Settings > Diagnostics turns it off", own = "Its settings page turns it off";
    assert(said({}, {}).empty());
    assert(said({{T, "1"}}, {}) == trace + all);
    assert(said({{F, "1"}}, {}) == flight + all);
    assert(said({{T, "1"}, {F, "1"}}, {}) == flight + all);
    // the game's own go first: Off there is KEY= (taken away)
    assert(said({{T, "1"}}, {{T, ""}}).empty());
    assert(said({{T, "1"}, {F, "1"}}, {{F, ""}}) == trace + all);
    assert(said({}, {{T, "1"}}) == trace + own);
    assert(said({{T, "1"}}, {{F, "1"}}) == flight + own);
    assert(said({{T, "0"}}, {{F, "0"}}).empty());
    // per-game settings off: the general ones alone
    assert(said({{"WINEPS4_PROFILES", "0"}, {T, "1"}}, {{T, ""}}) == trace + all);
    assert(said({{"WINEPS4_PROFILES", "0"}}, {{F, "1"}}).empty());
    // WinePS4's own tools
    assert(said({{T, "1"}}, {}, "/app0/wine/tricks.exe").empty());
    std::puts("gpu trace notice: ok");
}
"""
with tempfile.TemporaryDirectory() as tmp:
    exe = pathlib.Path(tmp) / "notice"
    subprocess.run(["clang++", "-std=c++20", "-O1", "-Wall", "-Werror", "-fsanitize=address,undefined", f"-I{ROOT}/shell", "-x", "c++", "-",
                    ROOT / "shell/gameprofile.cpp", "-o", exe], input=test, text=True, check=True)
    subprocess.run([exe], check=True)
