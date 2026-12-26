// A program pressed again while it starts (shell/startonce.h). Run from the repository root:
//   clang++ -std=c++20 -fsanitize=address,undefined tests/startonce.cpp -o /tmp/startonce && /tmp/startonce
#include "../shell/startonce.h"

#include <cstdio>

static int failures = 0;
static void check(bool ok, const char *what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    failures += !ok;
}

int main() {
    using namespace startonce;
    std::vector<Args> waiting;
    const Args game{"/data/Game/Game.exe"}, other{"/data/Other/Other.exe"}, options{"/data/Game/Game.exe", "-window"};
    check(queue(waiting, game), "the first press waits for Windows");
    check(!queue(waiting, game) && !queue(waiting, game), "two more presses add nothing");
    check(queue(waiting, other) && queue(waiting, options), "another program, or other options, do");
    check(waiting.size() == 3 && waiting[0] == game, "each starts once, in its order");

    std::map<int, std::string> running{{259, "Game.exe"}};
    check(coming(true, true, false, running, "Game.exe"), "no window yet: a press starts no second copy");
    check(!coming(false, true, false, running, "Other.exe"), "another tile starts");
    check(!coming(true, true, true, running, "Game.exe"), "its window was there: it may be started again");
    check(!coming(true, false, false, running, "Game.exe"), "three minutes with no window: it may be tried again");
    running.clear();
    check(!coming(true, true, false, running, "Game.exe"), "it ended before its window: at once");
    std::printf("%d failed\n", failures);
    return failures != 0;
}
