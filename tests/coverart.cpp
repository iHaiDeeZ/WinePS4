// (v01.65) The Library's pictures from the internet, on a PC and with no internet: which answers of Steam's and
// Wikipedia's count (artmatch.h, on answers as they send them), and the thread that asks (coverart.cpp, with a web of
// its own here). In WSL:
//   rm -rf /tmp/wineps4-art; clang++ -std=c++17 -O1 -fsanitize=address,undefined -DWINEPS4_HOST_TEST \
//     -DWINEPS4_ART_DIR='"/tmp/wineps4-art"' -Ishell tests/coverart.cpp shell/coverart.cpp -lpthread -o /tmp/coverart && /tmp/coverart
#include <atomic>
#include <chrono>
#include <cstdio>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <signal.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

#include "artmatch.h"
#include "coverart.h"
#include "webget.h"

extern "C" void ps4_kit_set_thread_priority(int) {}

static int failed = 0;
#define CHECK(x) do { if (!(x)) { failed++; std::printf("FAILED line %d: %s\n", __LINE__, #x); } } while (0)

static const char GTA[] = R"({"total":2,"items":[{"type":"app","name":"Grand Theft Auto IV: The Complete Edition","id":12210,"price":{"currency":"USD","initial":1999,"final":599},"platforms":{"windows":true}},{"type":"app","name":"Grand Theft Auto V Enhanced","id":3240220}]})";
static const char ASSETS[] = R"({"response":{"store_items":[{"item_type":0,"id":12210,"success":1,"appid":12210,"assets":{"asset_url_format":"steam/apps/12210/${FILENAME}?t=1721061564","main_capsule":"capsule_616x353.jpg","header":"header.jpg","library_capsule":"library_600x900.jpg","library_capsule_2x":"library_600x900_2x.jpg","library_hero":"library_hero.jpg"}}]}})";
static const char WIKI[] = R"w({"batchcomplete":"","query":{"pages":{"1":{"pageid":1,"ns":0,"title":"Ultimate Spider-Man","index":2,"thumbnail":{"source":"https://upload.wikimedia.org/comic.jpg"},"description":"Comic book series"},"2":{"pageid":2,"ns":0,"title":"Ultimate Spider-Man (video game)","index":1,"thumbnail":{"source":"https://upload.wikimedia.org/wikipedia/en/a/a9/Ultimate_Spider-Man_boxart.jpg","width":279,"height":357},"description":"2005 video game"},"3":{"pageid":3,"ns":0,"title":"Spider-Man 2 (2004 video game)","index":3,"description":"2004 video game"}}}})w";

// --- the web, here
static std::mutex web_lock;
static std::vector<std::string> asked;
static std::function<shell::WebAnswer(const std::string &, std::string &)> web;
static std::atomic<int> in_request{0};
static struct {  // (a new one goes in between two requests)
    template <class F> void operator=(F f) {
        std::lock_guard lock(web_lock);
        web = f;
    }
} now_web;

namespace shell {
WebAnswer web_get(const WebRequest &r) {
    std::string body;
    WebAnswer a;
    {
        std::lock_guard lock(web_lock);
        asked.push_back(r.url);
        a = web(r.url, body);
    }
    in_request++;
    for (size_t at = 0; a.error.empty() && at < body.size(); at += 1000) {
        if (r.progress && !r.progress(static_cast<long long>(body.size()), static_cast<long long>(at))) {
            a.stopped = true;
            break;
        }
        if (!r.write(body.data() + at, std::min<size_t>(1000, body.size() - at)))
            a.error = "it couldn't be written";
    }
    in_request--;
    return a;
}
} // namespace shell

static size_t requests() {
    std::lock_guard lock(web_lock);
    return asked.size();
}
static bool until(const std::function<bool()> &done, int ms = 5000) {
    for (int k = 0; k < ms / 10; k++) {
        if (done())
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return done();
}
static bool there(const std::string &path) { return !access(path.c_str(), F_OK); }

int main() {
    using namespace shell;
    using namespace shell::art;
    // titles
    CHECK(same_title("Grand Theft Auto IV", "Grand Theft Auto 4"));
    CHECK(same_title("FarCry2", "Far Cry\xc2\xae 2"));
    CHECK(same_title("Bully", "Bully: Scholarship Edition"));
    CHECK(same_title("Grand Theft Auto IV: The Complete Edition", "Grand Theft Auto IV"));
    CHECK(same_title("Marvel\xe2\x80\x99s Spider-Man", "Marvel's Spider-Man"));
    CHECK(!same_title("Mafia", "Mafia: Definitive Edition"));  // (a remake)
    CHECK(!same_title("Baldur's Gate", "Baldur's Gate: Enhanced Edition"));
    CHECK(!same_title("Portal", "Portal 2"));
    CHECK(!same_title("Resident Evil 4", "Resident Evil 4 Remake"));
    CHECK(!same_title("Far Cry", "Far Cry 2"));
    CHECK(!same_title("", "Portal") && !same_title("!!", "??"));
    CHECK(search_text("FarCry2") == "Far Cry 2" && search_text("GTA_IV") == "GTA IV" && search_text("Portal 2") == "Portal 2");
    CHECK(!worth_asking("game") && !worth_asking("Win64") && !worth_asking("ab") && worth_asking("Granny"));
    CHECK(url_escape("a b&c=\xc3\xa9") == "a%20b%26c%3D%C3%A9");
    // Steam's answers
    CHECK(steam_search_pick(GTA, "Grand Theft Auto IV") == "12210");
    CHECK(steam_search_pick(GTA, "Grand Theft Auto V").empty());  // ("Enhanced" alone doesn't say it is an edition)
    CHECK(steam_search_pick(GTA, "Bully").empty());
    CHECK(steam_search_pick("", "Bully").empty() && steam_search_pick("<html>", "Bully").empty() && steam_search_pick("{\"items\":7}", "Bully").empty());
    CHECK(steam_search_pick(R"({"items":[{"name":"Bully","id":-3},{"name":"Bully","id":"9"},{"name":"Bully","id":1e30}]})", "Bully").empty());
    const SteamArt a = steam_assets_pick(ASSETS);
    CHECK(a.cover == "https://shared.fastly.steamstatic.com/store_item_assets/steam/apps/12210/library_600x900_2x.jpg?t=1721061564");
    CHECK(a.background == "https://shared.fastly.steamstatic.com/store_item_assets/steam/apps/12210/library_hero.jpg?t=1721061564");
    CHECK(a.banner.find("capsule_616x353.jpg") != std::string::npos);
    CHECK(steam_assets_pick("{\"response\":{}}").cover.empty() && steam_assets_pick("[]").cover.empty());
    CHECK(steam_assets_pick(R"({"response":{"store_items":[{"assets":{"asset_url_format":"x/${FILENAME}","library_capsule":"../../evil.jpg","library_hero":"https://elsewhere/x.jpg"}}]}})").cover.empty());
    // Wikipedia's
    CHECK(wiki_pick(WIKI, "Ultimate Spider-Man") == "https://upload.wikimedia.org/wikipedia/en/a/a9/Ultimate_Spider-Man_boxart.jpg");
    CHECK(wiki_pick(WIKI, "Spider-Man 2").empty() && wiki_pick(WIKI, "Bully").empty() && wiki_pick("", "Bully").empty());
    // files
    CHECK(file_stem("12210", "x") == "steam-12210" && file_stem("", "Far Cry\xc2\xae 2/..") == "title-far-cry-2");
    CHECK(file_stem("", std::string(300, 'a')).size() == 86);
    CHECK(std::string(picture_ending("<html>")).empty());

    // the thread
    const std::string dir = "/tmp/wineps4-art/", jpeg = "\xff\xd8\xff" + std::string(5000, 'j');
    now_web = [&](const std::string &url, std::string &body) {
        WebAnswer w;
        w.code = 200;
        if (url.find("storesearch") != std::string::npos)
            body = url.find("Grand") != std::string::npos ? GTA : "{\"total\":0,\"items\":[]}";
        else if (url.find("GetItems") != std::string::npos)
            body = ASSETS;
        else if (url.find("wikipedia.org/w/api") != std::string::npos)
            body = WIKI;
        else
            body = jpeg;
        return w;
    };
    art_turn(false, false);
    art_want({{"", "Grand Theft Auto IV"}, {"", "Ultimate Spider-Man"}, {"", "Nothing Known Of It"}, {"", "game"}});
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(requests() == 0);  // (off: nothing is asked)
    art_turn(true, true);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(requests() == 0);  // (a program runs: it waits)
    art_turn(true, false);
    CHECK(until([&] { return there(dir + "title-nothing-known-of-it.none"); }, 20000));
    CHECK(!art_cover("", "Grand Theft Auto IV").empty() && !art_background("", "Grand Theft Auto IV").empty());
    CHECK(art_cover("", "Ultimate Spider-Man") == dir + "title-ultimate-spider-man.jpg" && art_background("", "Ultimate Spider-Man").empty());
    CHECK(there(dir + "title-ultimate-spider-man.none") && !there(dir + "title-grand-theft-auto-4.none"));
    CHECK(art_cover("", "Nothing Known Of It").empty());
    CHECK(art_arrived() && !art_arrived());
    for (const std::string &u : (std::lock_guard(web_lock), std::vector<std::string>(asked)))
        CHECK(u.find("term=game&") == std::string::npos && u.rfind("https://", 0) == 0);
    // the same again: nothing is asked for a second time
    size_t before = requests();
    art_want({{"", "Ultimate Spider-Man"}, {"", "Nothing Known Of It"}});
    std::this_thread::sleep_for(std::chrono::milliseconds(700));
    CHECK(requests() == before);
    // a server that turns it down says nothing about the game: no .none; and an error page isn't a picture
    now_web = [&](const std::string &, std::string &) { WebAnswer w; w.code = 503; w.error = "busy"; return w; };
    art_want({{"400", "Portal"}});
    CHECK(until([&] { return requests() > before; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(!there(dir + "steam-400.none") && art_cover("400", "Portal").empty());
    before = requests();
    std::this_thread::sleep_for(std::chrono::milliseconds(1200));
    CHECK(requests() == before);  // (it waits a while)
    now_web = [&](const std::string &url, std::string &body) { WebAnswer w; w.code = 200; body = url.find("GetItems") != std::string::npos ? ASSETS : "<html>" + std::string(500, 'x'); return w; };
    art_want({{"620", "Portal 2"}});
    CHECK(until([&] { return there(dir + "steam-620.none"); }, 10000));
    CHECK(art_cover("620", "Portal 2").empty());
    // Wikipedia can't be reached: Steam's games after such a one get theirs all the same, and it isn't asked for ever
    now_web = [&](const std::string &url, std::string &body) {
        WebAnswer w;
        w.code = 200;
        if (url.find("wikipedia") != std::string::npos)
            w.code = 0, w.error = "Connection timed out.";
        else
            body = url.find("GetItems") != std::string::npos ? ASSETS : url.find("storesearch") != std::string::npos ? "{\"items\":[]}" : jpeg;
        return w;
    };
    const std::vector<ArtWanted> mixed = {{"", "Old Game One"}, {"", "Old Game Two"}, {"", "Old Game Three"}, {"70", "Half-Life"}, {"240", "Counter-Strike Source"}};
    art_want(mixed);
    CHECK(until([&] { return !art_background("70", "Half-Life").empty() && !art_background("240", "Counter-Strike Source").empty(); }, 20000));
    CHECK(!there(dir + "title-old-game-one.none"));
    until([&] { const size_t n = requests(); std::this_thread::sleep_for(std::chrono::milliseconds(900)); return requests() == n; }, 20000);
    before = requests();
    art_want({mixed.begin(), mixed.begin() + 3});  // (the list again, as the desktop makes it after a picture)
    std::this_thread::sleep_for(std::chrono::milliseconds(6000));
    CHECK(requests() > before && requests() <= before + 6);  // (each once, a search and Wikipedia, then the wait)
    // a game with a cover of the user's own: only a background is looked for, so nothing goes to Wikipedia
    {
        std::lock_guard lock(web_lock);
        asked.clear();
    }
    art_want({{"", "My Own Cover", false}, {"380", "Half-Life 2 Episode One", false}});
    CHECK(until([&] { return !art_background("380", "Half-Life 2 Episode One").empty(); }, 10000));
    CHECK(art_cover("380", "Half-Life 2 Episode One").empty());
    {
        std::lock_guard lock(web_lock);
        for (const std::string &u : asked)
            CHECK(u.find("wikipedia") == std::string::npos && u.find("600x900") == std::string::npos);
    }
    // the user's own cover goes: the search for a background alone said nothing about a cover
    CHECK(until([&] { return there(dir + "title-my-own-cover.background.none"); }, 10000) && !there(dir + "title-my-own-cover.none"));
    before = requests();
    art_want({{"", "My Own Cover", false}});
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    CHECK(requests() == before);  // (not again before the two weeks are over)
    art_want({{"", "My Own Cover"}});
    CHECK(until([&] { return requests() > before; }));
    // the storage is full: that says nothing about the game (no .none), and its cover comes once there is room
    signal(SIGXFSZ, SIG_IGN);
    rlimit room;
    getrlimit(RLIMIT_FSIZE, &room);
    const rlimit full = {0, room.rlim_max};
    before = requests();
    std::fflush(stdout);
    setrlimit(RLIMIT_FSIZE, &full);
    art_want({{"500", "Left 4 Dead"}});
    const bool tried = until([&] { return requests() >= before + 2; });
    std::this_thread::sleep_for(std::chrono::milliseconds(800));
    setrlimit(RLIMIT_FSIZE, &room);
    CHECK(tried && !there(dir + "steam-500.none") && art_cover("500", "Left 4 Dead").empty());
    art_want({{"500", "Left 4 Dead"}, {"70", "Half-Life"}});
    CHECK(until([&] { return !art_cover("500", "Left 4 Dead").empty(); }, 10000));
    // a program starts in the middle of a picture: it is let go, and nothing half is kept
    std::atomic<bool> slow{true};
    now_web = [&](const std::string &url, std::string &body) {
        WebAnswer w;
        w.code = 200;
        if (url.find("GetItems") != std::string::npos)
            body = ASSETS;
        else {
            if (slow)
                art_turn(true, true);
            body = jpeg;
        }
        return w;
    };
    art_want({{"220", "Half-Life 2"}});
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    CHECK(art_cover("220", "Half-Life 2").empty() && !there(dir + "steam-220.none") && !there(dir + "steam-220.new"));
    slow = false;
    art_turn(true, false);
    CHECK(until([&] { return !art_cover("220", "Half-Life 2").empty() && !art_background("220", "Half-Life 2").empty(); }, 20000));
    std::puts(failed ? "FAILED" : "ok");
    std::fflush(stdout);
    _exit(failed != 0);
}
