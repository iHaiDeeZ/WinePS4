"""The keyboard's worker (ime_worker, ime_ready, ime_do from shell/hwkeyboard.cpp): a call that doesn't come back must not
hold the desktop's loop, and one that comes back late opens the keyboard again. Run in WSL."""
import concurrent.futures
import pathlib
import subprocess
import tempfile

source = (pathlib.Path(__file__).resolve().parent.parent / "shell/hwkeyboard.cpp").read_text()
part = source[source.index("std::mutex &ime_mutex"):source.index("// Opens libSceIme's keyboard: every user's")]
test = """
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <functional>
#include <mutex>
#include <thread>
using Clock = std::chrono::steady_clock;
void ps4_kit_set_thread_priority(int) {}
void trace(const char *what, int v) { std::printf("  %s (%d)\\n", what, v); }
bool ime_open = true;
float ime_reopen = 0;
int forgotten = 0;
void ime_forget() { forgotten++; }
""" + part + """
int main() {
    int r = 0;
    for (int i = 0; i < 20000; i++) {
        assert(ime_do([i] { return i; }, 1000, r) && r == i);
        assert(ime_open);
    }
    static std::atomic<bool> stuck{true};
    auto t0 = Clock::now();
    assert(!ime_do([] { while (stuck) std::this_thread::sleep_for(std::chrono::milliseconds(1)); return 7; }, 250, r));
    auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
    assert(waited >= 249 && waited < 600);
    t0 = Clock::now();  // the loop's next 1000 turns: none waits
    for (int i = 0; i < 1000; i++)
        assert(!ime_ready() && !ime_do([] { return 0; }, 250, r));
    assert(Clock::now() - t0 < std::chrono::milliseconds(200));
    stuck = false;
    while (!ime_ready())
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    assert(!ime_open && ime_restart && ime_reopen == 2.f && forgotten == 1);
    assert(ime_do([] { return 9; }, 1000, r) && r == 9);
    std::puts("keyboard worker: ok");
}
"""
with tempfile.TemporaryDirectory() as tmp:
    def run(sanitizer):
        exe = pathlib.Path(tmp) / sanitizer
        subprocess.run(["clang++", "-std=c++20", "-O1", "-Wall", f"-fsanitize={sanitizer}", "-x", "c++", "-", "-o", exe,
                        "-pthread"], input=test, text=True, check=True)
        # (its end counts too: the worker still waits then)
        return sanitizer + ":\n" + subprocess.run([exe], check=True, timeout=20, capture_output=True, text=True).stdout

    with concurrent.futures.ThreadPoolExecutor() as pool:
        print("".join(pool.map(run, ("thread", "address"))), end="")
