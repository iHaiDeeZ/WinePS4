// The updates' thread (shell/updates.cpp, v01.58) on a PC, with a server of tests/updates-net.py's in GitHub's place:
// that script builds and runs this. It takes the desktop's part: commands come on standard input, a line each, and
// what the card and the toasts would show goes to standard output.
#include <cstdio>
#include <cstdlib>

static const char *given(const char *name) {
    const char *v = std::getenv(name);
    return v ? v : "";
}
#define WINEPS4_DATA given("UPD_DATA")
#define WINEPS4_PKG given("UPD_PKG")
#define WINEPS4_CA_FILE given("UPD_CA")
#define WINEPS4_UPDATE_API given("UPD_API")
#define WINEPS4_UPDATE_RULES (UpdateRules{given("UPD_DOWNLOADS"), 1000, 1 << 30})
#define WINEPS4_UPDATE_RESERVE std::atoll(given("UPD_RESERVE"))
#define WINEPS4_UPDATE_HTTPS false
#define WINEPS4_UPDATE_SECOND 0.02
#include "../shell/webget.cpp"
#include "../shell/updates.cpp"

#include <iostream>

extern "C" {
void ps4_thread_register(void) {}
void ps4_thread_name(const char *) {}
void ps4_kit_set_thread_priority(int) {}
int ps4_net_why(const char *, char *, size_t) { return 0; }
int ps4_net_resolve_at(const char *, const uint32_t *, int, char *, size_t, char *, size_t) { return 0; }
void ps4_log_line(const char *text) { std::fprintf(stderr, "%s\n", text); }
static void (*exit_hook)(int, void *);
void ps4_kit_set_exit_hook(void (*hook)(int, void *)) { exit_hook = hook; }
}

int main() {
    using namespace shell;
    static std::atomic<bool> up{true}, program{false}, front{false}, done{false};
    program = front = *given("UPD_PROGRAM") != 0;
    updates_start(given("UPD_VERSION"), *given("UPD_CHECK_OFF") == 0, *given("UPD_DOWNLOAD_OFF") == 0);
    std::thread([] {  // (the desktop's loop)
        unsigned seen = ~0u;
        while (!done) {
            updates_turn(up, program);
            std::string text;
            if (!front && updates_message(text))
                std::printf("toast %s\n", text.c_str());
            if (const unsigned now = updates_serial(); now != seen) {
                seen = now;
                const UpdateStatus s = updates_status();
                static const char *const steps[] = {"nothing", "found", "waiting", "looking", "downloading", "again", "stopped", "ready", "failed"};
                std::printf("card %s %d %lld %lld %d%d|%s|%s\n", steps[static_cast<int>(s.step)], s.checking, s.done, s.total, s.can_download, s.can_stop,
                            update_text(s, given("UPD_VERSION"), "now").c_str(), s.error.c_str());
            }
            std::fflush(stdout);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }).detach();
    for (std::string line; std::getline(std::cin, line);) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line == "check") updates_check_now();
        else if (line == "download") updates_download_now();
        else if (line == "stop") updates_stop_download();
        else if (line == "program") program = front = true;
        else if (line == "behind") front = false;  // (it runs on, the desktop is in front)
        else if (line == "no program") program = front = false;
        else if (line == "switches off") updates_switches(false, false);
        else if (line == "remove") updates_end(true);
        else if (line == "exit") break;
    }
    done = true;
    if (exit_hook)
        exit_hook(0, nullptr);
    std::fflush(nullptr);
    std::_Exit(0);  // (as ps4-kit's exit(): its hook, then no atexit function and no destructor)
}
