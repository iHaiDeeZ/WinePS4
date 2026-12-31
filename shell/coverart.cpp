// The Library's pictures from the internet: see coverart.h.
#include "coverart.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <ctime>
#include <mutex>
#include <set>

#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

#include "artmatch.h"
#include "webget.h"

#ifndef WINEPS4_ART_DIR
#define WINEPS4_ART_DIR "/data/WinePS4/covers/auto"
#endif

extern "C" void ps4_kit_set_thread_priority(int priority);

namespace shell {
namespace {

const std::string &DIR = *new std::string(WINEPS4_ART_DIR);  // (never destroyed: the thread uses it at exit too)
constexpr int PRIORITY = 720;                // below a program's threads (port/include/ps4_prio.h)
constexpr long ASK_AGAIN = 14 * 24 * 3600;   // a game nothing was found for, seconds
constexpr size_t MOST = 12u << 20;           // a picture's size, at most

struct Art {
    std::mutex lock;
    std::condition_variable wake;
    std::vector<ArtWanted> wanted;
    bool changed = false;             // another list than the one the thread goes through
    std::atomic<bool> online{false}, program_runs{false}, arrived{false};
    bool started = false;
};
Art &the() {  // (never destroyed: its thread waits on it for as long as the app runs)
    static Art *const a = new Art;
    return *a;
}

long file_age(const std::string &path) {  // seconds, -1: no such file
    struct stat st{};
    if (stat(path.c_str(), &st) || !S_ISREG(st.st_mode))
        return -1;
    return std::max(0l, static_cast<long>(std::time(nullptr) - st.st_mtime));
}

std::string found(const std::string &appid, const std::string &title, const char *what) {
    const std::string stem = DIR + "/" + art::file_stem(appid, title) + what;
    for (const char *end : {".jpg", ".png", ".webp"})
        if (file_age(stem + end) >= 0)
            return stem + end;
    return {};
}

// The answer to one request. Trouble: no answer or a refusal, which says nothing about the game.
enum class Got { Yes, No, Trouble };

Got ask(const std::string &url, std::string &body) {
    for (int k = 0; k < 4 && the().online; k++)  // (a little time between two requests)
        usleep(100000);
    if (!the().online || the().program_runs)
        return Got::Trouble;
    body.clear();
    WebRequest request;
    request.url = url;
    request.https_only = true;
    request.seconds = 60;
    request.write = [&](const char *data, size_t n) {
        if (body.size() + n > MOST)
            return false;
        body.append(data, n);
        return true;
    };
    request.progress = [](long long, long long) { return the().online && !the().program_runs; };
    const WebAnswer answer = web_get(request);
    if (answer.error.empty() && !answer.stopped)
        return Got::Yes;
    return answer.code == 404 || answer.code == 403 || answer.code == 410 ? Got::No : Got::Trouble;
}

// Written beside its place, then put there: a picture is whole or not there
bool keep(const std::string &stem, const std::string &data) {
    const char *const end = art::picture_ending(data);
    if (!*end)
        return false;
    mkdir("/data/WinePS4/covers", 0777);
    mkdir(DIR.c_str(), 0777);
    const std::string temp = stem + ".new";
    FILE *f = std::fopen(temp.c_str(), "wb");
    if (!f)
        return false;
    bool ok = std::fwrite(data.data(), 1, data.size(), f) == data.size();
    ok &= std::fclose(f) == 0;
    ok = ok && std::rename(temp.c_str(), (stem + end).c_str()) == 0;
    if (!ok)
        unlink(temp.c_str());
    return ok;
}

Got picture(const std::string &url, const std::string &stem) {
    std::string data;
    const Got got = url.empty() ? Got::No : ask(url, data);
    if (got != Got::Yes)
        return got;
    if (!*art::picture_ending(data))
        return Got::No;       // (an error page)
    if (!keep(stem, data))
        return Got::Trouble;  // (the storage is full: that says nothing about the game)
    the().arrived = true;
    return Got::Yes;
}

// One game: false when the internet gave trouble (it is asked for again later). only_wiki: it was Wikipedia, so Steam's
// games are still worth asking for.
bool look_for(const ArtWanted &w, bool &only_wiki) {
    const std::string stem = DIR + "/" + art::file_stem(w.appid, w.title);
    const std::string none = stem + (w.cover ? ".none" : ".background.none");  // (the second says nothing about a cover)
    const bool has_cover = !w.cover || !art_cover(w.appid, w.title).empty(), has_background = !art_background(w.appid, w.title).empty();
    const long whole = file_age(stem + ".none"), asked = whole >= 0 && whole < ASK_AGAIN ? whole : file_age(none);
    if ((has_cover && has_background) || (asked >= 0 && asked < ASK_AGAIN) || (w.appid.empty() && !art::worth_asking(w.title)))
        return true;
    std::string appid = w.appid, body;
    if (appid.empty()) {
        const Got got = ask(art::steam_search_url(w.title), body);
        if (got == Got::Trouble)
            return false;
        if (got == Got::Yes)
            appid = art::steam_search_pick(body, w.title);
    }
    art::SteamArt pictures;
    if (!appid.empty()) {
        const Got got = ask(art::steam_assets_url(appid), body);
        if (got == Got::Trouble)
            return false;
        if (got == Got::Yes)
            pictures = art::steam_assets_pick(body);
    }
    Got cover = has_cover ? Got::Yes : picture(pictures.cover, stem);
    if (cover == Got::Trouble)
        return false;
    if (cover == Got::No) {
        Got got = appid.empty() ? ask(art::wiki_search_url(w.title), body) : Got::No;
        if (got == Got::Yes)
            got = picture(art::wiki_pick(body, w.title), stem);
        if (got == Got::Trouble)
            return only_wiki = true, false;
        cover = got == Got::Yes ? got : picture(pictures.banner, stem);
        if (cover == Got::Trouble)
            return false;
    }
    const Got background = has_background ? Got::Yes : picture(pictures.background, stem + ".background");
    if (background == Got::Trouble)
        return false;
    std::fprintf(stderr, "shell: the Library's pictures: %s: %s, %s\n", w.title.c_str(),
                 cover == Got::Yes ? "a cover" : "no cover found", background == Got::Yes ? "a background" : "no background");
    if (cover != Got::Yes || background != Got::Yes) {  // (what is missing: asked for again in two weeks)
        mkdir("/data/WinePS4/covers", 0777);
        mkdir(DIR.c_str(), 0777);
        if (FILE *f = std::fopen(none.c_str(), "w")) {
            std::fprintf(f, "asked for on this file's date\n");
            std::fclose(f);
        }
    } else {
        unlink(none.c_str());
    }
    return true;
}

void *art_thread(void *) {
#ifndef WINEPS4_HOST_TEST
    ps4_kit_set_thread_priority(PRIORITY);
#endif
    Art &a = the();
    std::set<std::string> trouble;  // the games whose requests failed the last time
    for (;;) {
        std::vector<ArtWanted> list;
        {
            std::unique_lock lock(a.lock);
            a.wake.wait(lock, [&] { return a.changed; });
            a.changed = false;
            list = a.wanted;
        }
        // (those go last: a picture that comes changes the list, and it starts again from the front)
        std::stable_partition(list.begin(), list.end(), [&](const ArtWanted &w) { return !trouble.count(art::file_stem(w.appid, w.title)); });
        for (size_t in_a_row = 0, failed = 0; !list.empty();) {  // (failed: so many at the list's end had trouble in this round)
            {
                std::unique_lock lock(a.lock);
                if (a.changed)
                    break;
                if (!a.online || a.program_runs) {
                    a.wake.wait_for(lock, std::chrono::seconds(2));
                    continue;
                }
            }
            const std::string name = art::file_stem(list.front().appid, list.front().title);
            bool only_wiki = false;
            if (look_for(list.front(), only_wiki)) {
                trouble.erase(name);
                list.erase(list.begin());
                in_a_row = 0;
                continue;
            }
            std::unique_lock lock(a.lock);
            if (!a.online || a.program_runs)
                continue;  // (let go because of that: the same one again)
            trouble.insert(name);
            std::rotate(list.begin(), list.begin() + 1, list.end());  // (the others first: one address may be the trouble)
            in_a_row = only_wiki ? 0 : in_a_row + 1;
            if (++failed >= list.size() || in_a_row >= 3) {           // (all of them, or no internet: a while later)
                in_a_row = failed = 0;
                a.wake.wait_for(lock, std::chrono::minutes(10), [&] { return a.changed; });
            }
        }
    }
    return nullptr;
}

} // namespace

std::string art_cover(const std::string &appid, const std::string &title) { return found(appid, title, ""); }
std::string art_background(const std::string &appid, const std::string &title) { return found(appid, title, ".background"); }

void art_want(std::vector<ArtWanted> list) {
    Art &a = the();
    std::lock_guard lock(a.lock);
    const auto same = [&] {
        if (list.size() != a.wanted.size())
            return false;
        for (size_t i = 0; i < list.size(); i++)
            if (list[i].appid != a.wanted[i].appid || list[i].title != a.wanted[i].title || list[i].cover != a.wanted[i].cover)
                return false;
        return true;
    };
    if (same())
        return;
    a.wanted = std::move(list);
    a.changed = true;
    if (!a.started && !a.wanted.empty()) {
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, 512 << 10);
        pthread_t thread;
        if (pthread_create(&thread, &attr, art_thread, nullptr) == 0) {
            pthread_detach(thread);
            a.started = true;
        }
        pthread_attr_destroy(&attr);
    }
    a.wake.notify_all();
}

void art_turn(bool online, bool program_runs) {
    Art &a = the();
    const bool was_online = a.online.exchange(online), ran = a.program_runs.exchange(program_runs);
    if (was_online != online || ran != program_runs)
        a.wake.notify_all();
}

bool art_arrived() { return the().arrived.exchange(false); }

} // namespace shell
