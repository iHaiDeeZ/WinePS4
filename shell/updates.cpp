// WinePS4's updates: see updates.h.
//
// /data/WinePS4/updates.txt keeps what a restart must know: when GitHub was last asked, the newer release, whose
// part is in /data/pkg, the package there that was read and found right, and what the user was told.
#include "updates.h"
#include "shell.h"
#include "webget.h"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <deque>
#include <mutex>
#include <thread>

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

extern "C" {
#include "../port/include/ps4_prio.h"
void ps4_kit_set_exit_hook(void (*hook)(int status, void *caller));
}

// (a test build gives others: tests/updates-net.cpp; the app's has these alone)
#ifndef WINEPS4_DATA
#define WINEPS4_DATA "/data/WinePS4"
#endif
#ifndef WINEPS4_PKG
#define WINEPS4_PKG "/data/pkg"
#endif
#ifndef WINEPS4_UPDATE_API
#define WINEPS4_UPDATE_API "https://api.github.com/repos/iHaiDeeZ/WinePS4/releases?per_page=30"
#endif
#ifndef WINEPS4_UPDATE_RULES
#define WINEPS4_UPDATE_RULES UpdateRules{}
#endif
#ifndef WINEPS4_UPDATE_RESERVE
#define WINEPS4_UPDATE_RESERVE (1LL << 30)  // what must stay free on /data
#endif
#ifndef WINEPS4_UPDATE_HTTPS
#define WINEPS4_UPDATE_HTTPS true
#endif
#ifndef WINEPS4_UPDATE_SECOND
#define WINEPS4_UPDATE_SECOND 1.0           // (a test's pauses are shorter)
#endif

namespace shell {

namespace {

struct Message {
    std::string key, version, text;  // key: what updates.txt notes once it was shown
};

// Why the thread leaves what it does
enum class Leave { No, End, Check, Stop, Program, Off };

struct Updater {
    // the desktop's: read by the thread
    std::atomic<bool> check_on{true}, download_on{true}, ready{false}, program_runs{false};
    std::atomic<bool> check_wanted{false}, download_wanted{false}, stop_wanted{false};
    std::atomic<bool> end{false}, files_go{false}, gone{false};
    // the thread's: read by the desktop (the lock is held for a copy, never over the network or the disk)
    std::mutex lock;
    UpdateStatus shown;
    std::deque<Message> messages;
    std::deque<Message> told;         // shown by the desktop, not noted yet
    std::atomic<bool> any_told{false}, any_word{false};  // (there is one; the desktop said something: see work)
    std::atomic<unsigned> serial{0};

    // the thread's alone from here on
    std::string running;
    bool by_itself = false;           // (a build with no version does nothing by itself)
    UpdateNotes kept;                 // updates.txt
    UpdateRelease release;            // the newer one (found)
    bool found = false;
    UpdateStatus now;
    std::string check_error, error;   // the last check's, the download's
    std::string wanted_error;         // why Check now got no answer: shown first, until GitHub answers one
    bool forced = false;              // Download now: whatever runs, whatever the switches say
    bool asked = false;               // Check now found it: the first switch may be off
    bool looked = false;              // what is in /data/pkg under the package's name was read
    bool ready_file = false;          // and it is the package
    bool given_up = false;            // until the next check or Download now
    bool recheck = false;             // the file on GitHub isn't the one it told of: asked again, once
    int failures = 0, suspects = 0, check_failures = 0;
    long long furthest = 0;           // the most bytes of it a try has got to: only more than that is progress
    double next_try = 0, next_check = 0, idle_since = 0, next_look = 0, published = 0;
    // the part's checksum so far, over its first sha_bytes bytes (-1: not known, the part is read again)
    Sha256 sha;
    long long sha_bytes = -1;
};

// (never destroyed: at the app's exit() the thread may still be on its way out)
Updater &self() {
    static Updater *u = new Updater;
    return *u;
}

double seconds() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count() / WINEPS4_UPDATE_SECOND;
}

void log(const std::string &text) { ps4_log_line(("wineps4: updates: " + text).c_str()); }

// A path's size: -1 when nothing is there, -2 when it isn't a plain file
long long plain_file(const std::string &path, long long *changed = nullptr) {
    struct stat st;
    if (lstat(path.c_str(), &st))
        return errno == ENOENT || errno == ENOTDIR ? -1 : -2;
    if (!S_ISREG(st.st_mode))
        return -2;
    if (changed)
        *changed = static_cast<long long>(st.st_mtime);
    return static_cast<long long>(st.st_size);
}

std::string package_path(const std::string &version) { return std::string(WINEPS4_PKG) + "/" + update_file(version); }

// --- updates.txt -----------------------------------------------------------------------------------------

std::string notes_path() { return std::string(WINEPS4_DATA) + "/updates.txt"; }

void load_notes(Updater &u) {
    std::string text;
    if (FILE *f = std::fopen(notes_path().c_str(), "rb")) {
        char buffer[4096];
        size_t n;
        while (text.size() < (1u << 16) && (n = std::fread(buffer, 1, sizeof buffer, f)) > 0)
            text.append(buffer, n);
        std::fclose(f);
    }
    u.kept = read_update_notes(text);
}

void save_notes(Updater &u) {
    if (u.files_go)
        return;
    const std::string path = notes_path(), part = path + ".new", text = write_update_notes(u.kept);
    FILE *f = std::fopen(part.c_str(), "wb");
    if (!f)
        return;
    const bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
    if (std::fclose(f) != 0 || !ok || std::rename(part.c_str(), path.c_str()))
        unlink(part.c_str());
}

long long number(const Updater &u, const char *key) {
    const auto it = u.kept.find(key);
    return it == u.kept.end() ? 0 : std::strtoll(it->second.c_str(), nullptr, 10);
}

std::string noted(const Updater &u, const char *key) {
    const auto it = u.kept.find(key);
    return it == u.kept.end() ? std::string() : it->second;
}

// --- What it does, for the desktop ------------------------------------------------------------------

// What the desktop has shown is noted (from the long work too: the app may end in the middle of it)
void note_told(Updater &u) {
    if (!u.any_told.exchange(false))
        return;
    std::deque<Message> told;
    {
        std::lock_guard guard(u.lock);
        told.swap(u.told);
    }
    for (const Message &m : told)
        u.kept[m.key] = m.version;
    save_notes(u);
}

// (download: what Looking reads is its part, not a file under the package's name)
void publish(Updater &u, UpdateStep step, bool download = false) {
    note_told(u);
    u.published = seconds();
    u.now.step = step;
    u.now.program_runs = u.program_runs;
    u.now.version = u.found ? u.release.version : "";
    u.now.notes = u.found ? u.release.notes : std::vector<std::string>();
    u.now.total = u.found ? u.release.size : 0;
    u.now.checked = number(u, "listed");
    u.now.error = !u.wanted_error.empty() && step != UpdateStep::Downloading ? u.wanted_error
                  : !u.error.empty()                                        ? u.error
                  : u.found && !u.release.problem.empty()                   ? u.release.problem
                  : step == UpdateStep::Failed                              ? "What GitHub sends isn't the package its release tells of. Download now tries again."
                                                                            : u.check_error;
    u.now.retry_in = step == UpdateStep::Again ? static_cast<int>(std::max(0.0, u.next_try - u.published) + 0.99) : 0;
    u.now.can_stop = step == UpdateStep::Downloading || (step == UpdateStep::Looking && download);
    u.now.can_download = u.found && u.release.problem.empty() && step != UpdateStep::Looking && step != UpdateStep::Downloading &&
                         step != UpdateStep::Ready;
    std::lock_guard guard(u.lock);
    if (u.shown == u.now)
        return;
    u.shown = u.now;
    u.serial++;
}

void tell(Updater &u, const char *key, const std::string &text) {
    if (noted(u, key) == u.release.version)
        return;
    std::lock_guard guard(u.lock);
    for (const Message &m : u.messages)
        if (m.key == key && m.version == u.release.version)
            return;
    u.messages.clear();  // (one before it is old news)
    u.messages.push_back({key, u.release.version, text});
}

// --- The release -------------------------------------------------------------------------------------------

bool wants_by_itself(const Updater &u) { return u.by_itself && u.download_on && (u.check_on || u.asked); }

void forget_part(Updater &u) {
    // (updates.txt's word for it: this app's own; its name is looked at again before a file goes)
    const std::string name = noted(u, "part");
    if (update_part_name(name) && plain_file(std::string(WINEPS4_PKG) + "/" + name) >= 0)
        unlink((std::string(WINEPS4_PKG) + "/" + name).c_str());
    u.kept.erase("part");
    u.kept.erase("part_sha256");
    u.sha_bytes = -1;
}

void take_release(Updater &u, const UpdateRelease &r) {
    const bool same = u.found && r.version == u.release.version && r.sha256 == u.release.sha256 && r.size == u.release.size && r.url == u.release.url;
    u.release = r;
    u.found = true;
    if (!same) {
        u.looked = u.ready_file = u.forced = false;
        u.suspects = 0;
        u.furthest = 0;
        u.now.done = 0;
        u.sha_bytes = -1;
    }
    u.kept["version"] = r.version;
    u.kept["url"] = r.url;
    u.kept["size"] = std::to_string(r.size);
    u.kept["sha256"] = r.sha256;
    u.kept["problem"] = r.problem;
    u.kept["note1"] = r.notes.size() > 0 ? r.notes[0] : "";
    u.kept["note2"] = r.notes.size() > 1 ? r.notes[1] : "";
}

void drop_release(Updater &u) {
    u.found = u.looked = u.ready_file = u.forced = u.given_up = false;
    u.release = UpdateRelease{};
    u.now.done = 0;
    u.error.clear();
    for (const char *key : {"version", "url", "size", "sha256", "problem", "note1", "note2"})
        u.kept.erase(key);
}

// What updates.txt knows of the newer release, looked at as GitHub's word was
void remember_release(Updater &u) {
    UpdateRelease r;
    r.version = noted(u, "version");
    r.url = noted(u, "url");
    r.sha256 = noted(u, "sha256");
    r.size = number(u, "size");
    for (const char *key : {"note1", "note2"})
        if (const std::string line = clean_line(noted(u, key)); !line.empty())
            r.notes.push_back(line);
    const auto version = parse_version(r.version);
    if (!version || *version <= parse_version(u.running).value_or(Version{})) {
        drop_release(u);  // (it runs now, or never was)
        if (!noted(u, "part").empty())
            forget_part(u);
        return;
    }
    r.problem = !noted(u, "problem").empty() ? noted(u, "problem") : update_problem(r, WINEPS4_UPDATE_RULES);
    take_release(u, r);
}

// --- Asking GitHub --------------------------------------------------------------------------------------

void check(Updater &u, bool wanted) {
    u.now.checking = true;
    u.check_error.clear();
    if (wanted)
        u.wanted_error.clear();
    publish(u, u.now.step);
    std::string text;
    WebRequest request;
    request.url = WINEPS4_UPDATE_API;
    request.api = true;
    request.https_only = WINEPS4_UPDATE_HTTPS;
    request.seconds = 60;
    request.text = &text;
    request.progress = [&](long long, long long) {
        note_told(u);
        return !u.end && (wanted || !u.program_runs || u.forced);
    };
    const WebAnswer answer = web_get(request);
    u.now.checking = false;
    if (answer.stopped)
        return;  // (a program started: once it ended)
    // (no answer, or one that broke off on the way: not GitHub's word, so asked again soon)
    if (answer.code == 0 || (answer.code < 400 && !answer.error.empty())) {
        u.next_check = seconds() + recheck_pause(++u.check_failures);
        if (answer.certificate)
            (wanted ? u.wanted_error : u.check_error) = "GitHub's certificate was refused: look whether the PS4's date and time are right (its Settings > Date and Time).";
        else if (wanted)
            u.wanted_error = "GitHub could not be reached: is the PS4 connected to the internet? (" + answer.error + ")";
        if (u.check_failures == 1 || wanted)
            log("GitHub could not be asked: " + answer.error);
        return;
    }
    u.check_failures = 0;
    u.wanted_error.clear();
    u.kept["checked"] = std::to_string(static_cast<long long>(std::time(nullptr)));
    UpdatePick pick;
    if (answer.error.empty())
        pick = pick_update(text, u.running, WINEPS4_UPDATE_RULES);
    else
        pick.error = answer.error;
    if (!pick.error.empty()) {
        (wanted ? u.wanted_error : u.check_error) = pick.error;
        log("the check failed: " + pick.error);
        save_notes(u);
        return;
    }
    u.kept["listed"] = u.kept["checked"];
    u.given_up = false;
    u.error.clear();
    u.failures = 0;
    u.next_try = 0;
    if (!u.ready_file)
        u.looked = false;
    if (pick.newer) {
        take_release(u, pick.release);
        if (!noted(u, "part_sha256").empty() && noted(u, "part_sha256") != u.release.sha256)
            forget_part(u);  // (an older release's, or one that was replaced)
        log("v" + u.release.version + " is out (this is v" + u.running + ")" + (u.release.problem.empty() ? "" : ": " + u.release.problem));
    } else {
        drop_release(u);
        if (!noted(u, "part").empty())
            forget_part(u);
        log("v" + u.running + " is up to date");
    }
    if (wanted)
        u.asked = true;
    save_notes(u);
}

// --- The package -----------------------------------------------------------------------------------------

Leave why_leave(const Updater &u) {
    if (u.end) return Leave::End;
    if (u.stop_wanted) return Leave::Stop;
    if (u.check_wanted) return Leave::Check;
    if (u.program_runs && !u.forced) return Leave::Program;
    if (!u.forced && !wants_by_itself(u)) return Leave::Off;
    return Leave::No;
}

// (toast: said even after "downloading to /data/pkg", which would be the last word otherwise)
void give_up(Updater &u, const std::string &why, const std::string &toast = {}) {
    if (!toast.empty()) {
        tell(u, "told_space", toast);
        if (noted(u, "told") != u.release.version) {
            u.kept["told"] = u.release.version;
            save_notes(u);
        }
    }
    u.given_up = true;
    u.forced = false;
    u.error = why;
    log("v" + u.release.version + " isn't downloaded: " + why);
}

void try_again(Updater &u, const std::string &why) {
    const int pause = retry_pause(++u.failures);
    if (pause < 0)
        return give_up(u, "It stopped too often: " + why);
    u.error = why;
    u.next_try = seconds() + pause;
    log("v" + u.release.version + "'s download stopped, again in " + std::to_string(pause) + " s: " + why);
}

// The file on GitHub isn't the one its release told of: a new list may tell of another. The same again: no more
// of this one by itself (2 GB each time)
void suspect(Updater &u, const std::string &why) {
    if (++u.suspects > 1) {
        u.kept["bad"] = u.release.sha256;
        save_notes(u);
        return give_up(u, why);
    }
    u.recheck = true;
    u.error = why;
    u.next_try = seconds() + 5;
    log("v" + u.release.version + ": " + why + " GitHub is asked again");
}

// A file's first `bytes` bytes into sha; false: it can't be read, or the thread is wanted elsewhere (left).
// download: it is a part, to be gone on with
bool read_file(Updater &u, const std::string &path, long long bytes, Sha256 &sha, Leave &left, bool download) {
    left = Leave::No;
    const int fd = open(path.c_str(), O_RDONLY);
    if (fd < 0)
        return false;
    std::vector<unsigned char> buffer(1 << 18);
    long long done = 0;
    while (done < bytes) {
        left = why_leave(u);
        if ((left == Leave::Off || left == Leave::Stop) && !download)
            left = Leave::No;  // (what is there is looked at with the switch off too; no download to stop)
        if (left != Leave::No)
            break;
        const ssize_t n = read(fd, buffer.data(), static_cast<size_t>(std::min<long long>(bytes - done, static_cast<long long>(buffer.size()))));
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        sha.add(buffer.data(), static_cast<size_t>(n));
        done += n;
        u.now.done = done;
        if (seconds() - u.published > 0.25)
            publish(u, UpdateStep::Looking, download);
    }
    close(fd);
    return done == bytes;
}

void package_ready(Updater &u) {
    u.looked = u.ready_file = true;
    u.forced = u.given_up = false;
    u.error.clear();
    u.now.done = u.release.size;
    u.next_look = seconds() + 10;
    u.kept["had"] = u.release.sha256;
    u.kept["told"] = u.release.version;  // (that it is out: this says it too)
    forget_part(u);
    save_notes(u);
    tell(u, "told_ready", "WinePS4 v" + u.release.version + " is in /data/pkg: close WinePS4 and install it with GoldHEN's Package Installer");
}

// What /data/pkg has under the package's name: the package (read once: its size, time and checksum are noted),
// nothing, or a file that is left alone
void look(Updater &u) {
    const std::string path = package_path(u.release.version), file = update_file(u.release.version);
    long long changed = 0;
    const long long size = plain_file(path, &changed);
    if (size == -1) {
        u.looked = true;
        return;
    }
    std::string sha256;
    if (size == u.release.size) {
        if (noted(u, "seen") == file && number(u, "seen_size") == size && number(u, "seen_time") == changed) {
            sha256 = noted(u, "seen_sha256");
        } else {
            if (u.program_runs && !u.forced)
                return;  // (2 GB to read: later)
            Sha256 sha;
            Leave left;
            publish(u, UpdateStep::Looking);
            const bool all = read_file(u, path, size, sha, left, false);
            u.now.done = 0;
            if (left != Leave::No)
                return;  // (later)
            if (all) {
                sha256 = sha.hex();
                u.kept["seen"] = file;
                u.kept["seen_size"] = std::to_string(size);
                u.kept["seen_time"] = std::to_string(changed);
                u.kept["seen_sha256"] = sha256;
                save_notes(u);
            }
        }
    }
    u.looked = true;
    if (sha256 == u.release.sha256)
        return package_ready(u);
    give_up(u, "/data/pkg already has another " + file + ", which is left as it is: move or delete it, then press Download now.");
}

// The part's file as the download writes it: a buffer's worth at a time, the checksum along with it
struct PartFile {
    Updater &u;
    int fd;
    std::string buffer;
    size_t unsynced = 0;
    int failed = 0;         // write's errno
    bool too_long = false;

    bool flush() {
        for (size_t at = 0; at < buffer.size() && !failed;) {
            const ssize_t n = ::write(fd, buffer.data() + at, buffer.size() - at);
            if (n > 0)
                at += static_cast<size_t>(n);
            else if (n == 0 || errno != EINTR)
                failed = n == 0 ? ENOSPC : errno;
        }
        unsynced += buffer.size();
        buffer.clear();
        if (unsynced >= (64u << 20) && !failed) {  // (a little at a time: never 2 GB at the end, as a game starts)
            unsynced = 0;
            fsync(fd);
        }
        return !failed;
    }
    bool add(const char *data, size_t n) {
        if (u.sha_bytes + static_cast<long long>(n) > u.release.size) {
            too_long = true;
            return false;
        }
        u.sha.add(reinterpret_cast<const unsigned char *>(data), n);
        u.sha_bytes += static_cast<long long>(n);
        buffer.append(data, n);
        return buffer.size() < (1u << 20) || flush();
    }
    bool restart() {
        buffer.clear();
        u.sha = Sha256{};
        u.sha_bytes = 0;
        if (ftruncate(fd, 0) || lseek(fd, 0, SEEK_SET) != 0)
            failed = errno;
        return !failed;
    }
};

void download(Updater &u) {
    const UpdateRelease &r = u.release;
    const std::string path = package_path(r.version), part = path + ".part", part_name = update_file(r.version) + ".part";
    u.error.clear();
    struct stat st;
    mkdir(WINEPS4_PKG, 0777);
    if (stat(WINEPS4_PKG, &st) || !S_ISDIR(st.st_mode))
        return give_up(u, "The folder /data/pkg could not be made.");
    if (plain_file(path) != -1) {  // (someone put it there meanwhile)
        u.looked = false;
        return;
    }
    if (!noted(u, "part").empty() && noted(u, "part") != part_name)
        forget_part(u);
    const long long on_disk = plain_file(part);
    if (on_disk == -2)
        return give_up(u, "/data/pkg/" + part_name + " isn't a plain file: delete it, then press Download now.");
    const PartPlan plan = plan_part(on_disk, noted(u, "part_sha256"), r.sha256, r.size);
    long long have = plan == PartPlan::Fresh ? 0 : on_disk;
    struct statvfs fs;
    if (!statvfs(WINEPS4_PKG, &fs)) {
        // (a part that starts again gives its own room back first)
        const long long room = static_cast<long long>(fs.f_bavail) * static_cast<long long>(fs.f_frsize) + (have ? 0 : std::max(0LL, on_disk));
        if (const long long missing = space_missing(room, r.size, have, WINEPS4_UPDATE_RESERVE))
            return give_up(u, "Not enough space on /data: " + update_size(missing) + " more must be free (the package takes " +
                                  update_size(r.size - have) + ", and " + update_size(WINEPS4_UPDATE_RESERVE) + " has to stay free).",
                           "WinePS4 v" + r.version + " is out, but /data needs " + update_size(missing) + " more free: see Settings > System > Updates");
    }
    // (only now: with too little room it would not be true)
    tell(u, "told", "WinePS4 v" + r.version + " is out: downloading to /data/pkg");
    // (noted first: what is found there after a crash is this release's)
    if (noted(u, "part") != part_name || noted(u, "part_sha256") != r.sha256) {
        if (on_disk >= 0 && have == 0)
            unlink(part.c_str());
        u.kept["part"] = part_name;
        u.kept["part_sha256"] = r.sha256;
        save_notes(u);
    }
    // the part on the disk is read, unless this run wrote it
    if (have > 0 && u.sha_bytes != have) {
        u.sha = Sha256{};
        u.sha_bytes = -1;
        Leave left;
        Sha256 sha;
        publish(u, UpdateStep::Looking, true);
        const bool all = read_file(u, part, have, sha, left, true);
        if (left != Leave::No) {
            u.now.done = have;  // (what is here, not how much of it was read)
            return;
        }
        if (all) {
            u.sha = sha;
            u.sha_bytes = have;
        } else {
            have = 0;  // (it can't be read: from the start)
        }
    }
    const int fd = open(part.c_str(), O_WRONLY | O_CREAT, 0666);
    if (fd < 0)
        return give_up(u, "/data/pkg/" + part_name + " could not be written: " + std::strerror(errno) + ".");
    PartFile file{u, fd, {}};
    bool placed = have > 0 ? lseek(fd, static_cast<off_t>(have), SEEK_SET) == static_cast<off_t>(have) : file.restart();
    if (!placed) {
        u.sha_bytes = -1;
        close(fd);
        return give_up(u, "/data/pkg/" + part_name + " could not be written.");
    }
    if (have < r.size) {
        u.now.done = have;
        u.furthest = std::max(u.furthest, have);
        publish(u, UpdateStep::Downloading);
        log("v" + r.version + ": downloading to /data/pkg" + (have ? ", from " + update_size(have) + " on" : std::string()));
        bool refused = false;
        WebRequest request;
        request.url = r.url;
        request.plain = true;
        request.https_only = WINEPS4_UPDATE_HTTPS;
        request.from = have;
        request.begin = [&](const WebHead &head) {
            switch (plan_answer(head.code, head.content_range, head.length, have, r.size)) {
            case AnswerPlan::Append: return true;
            case AnswerPlan::Restart: have = 0; return file.restart();
            case AnswerPlan::Refuse: refused = true; break;
            }
            return false;
        };
        request.write = [&](const char *data, size_t n) { return file.add(data, n); };
        request.progress = [&](long long, long long) {
            note_told(u);
            u.now.done = std::max(0LL, u.sha_bytes);
            if (seconds() - u.published > 0.25)
                publish(u, UpdateStep::Downloading);
            return why_leave(u) == Leave::No;
        };
        const WebAnswer answer = web_get(request);
        file.flush();
        if (u.sha_bytes - u.furthest >= 16 << 20)
            u.failures = 0;  // (it does get on; the same bytes again, from a server without ranges, are no progress)
        u.furthest = std::max(u.furthest, u.sha_bytes);
        if (file.failed) {
            u.sha_bytes = -1;
            close(fd);
            if (file.failed == ENOSPC)
                return give_up(u, "The PS4's storage is full.",
                               "WinePS4 v" + r.version + "'s download stopped, the PS4's storage is full: see Settings > System > Updates");
            return give_up(u, "/data/pkg/" + part_name + " could not be written: " + std::strerror(file.failed) + ".");
        }
        u.now.done = std::max(0LL, u.sha_bytes);
        if (refused || file.too_long || answer.code == 416) {
            const bool ranges = answer.code == 206 || answer.code == 416;
            file.restart();
            close(fd);
            u.now.done = 0;
            if (ranges && !file.too_long)
                return try_again(u, "The server did not go on where the download had stopped: from the start.");
            return suspect(u, "The file on GitHub has another size than its release says.");
        }
        if (u.sha_bytes < r.size || !answer.error.empty()) {
            close(fd);
            if (answer.stopped)
                return;  // (the part and its checksum so far stay)
            if (answer.code == 404 || answer.code == 410)
                return suspect(u, "The package is no longer at its address on GitHub (HTTP " + std::to_string(answer.code) + ").");
            if (answer.certificate)
                return try_again(u, "The server's certificate was refused: look whether the PS4's date and time are right.");
            return try_again(u, answer.error.empty() ? "The connection ended early." : answer.error);
        }
    }
    Sha256 whole = u.sha;
    const bool right = whole.hex() == r.sha256;
    const bool kept = right && !fsync(fd);
    if (close(fd) || !right || !kept) {
        u.sha_bytes = -1;
        if (right)
            return give_up(u, "/data/pkg/" + part_name + " could not be written.");
        unlink(part.c_str());
        u.now.done = 0;
        return suspect(u, "The package's SHA-256 checksum isn't the one its release gives.");
    }
    // (rename would put it over a file of that name)
    if (plain_file(path) != -1) {
        u.looked = false;
        return;
    }
    if (std::rename(part.c_str(), path.c_str()))
        return give_up(u, "/data/pkg/" + update_file(r.version) + " could not be named: " + std::strerror(errno) + ".");
    long long changed = 0;
    plain_file(path, &changed);
    u.kept["seen"] = update_file(r.version);
    u.kept["seen_size"] = std::to_string(r.size);
    u.kept["seen_time"] = std::to_string(changed);
    u.kept["seen_sha256"] = r.sha256;
    log("v" + r.version + " is in /data/pkg, its checksum is right");
    package_ready(u);
}

// --- The thread -------------------------------------------------------------------------------------------

// Where the newer release stands; Downloading: it can go on now
UpdateStep where(const Updater &u) {
    if (!u.found) return UpdateStep::Nothing;
    if (u.ready_file) return UpdateStep::Ready;
    if (!u.release.problem.empty() || u.given_up) return UpdateStep::Failed;
    if (!u.forced) {
        if (noted(u, "bad") == u.release.sha256) return UpdateStep::Failed;
        if (noted(u, "stopped") == u.release.version) return UpdateStep::Stopped;
        // (a package that was there and is gone isn't fetched again by itself)
        if (!wants_by_itself(u) || noted(u, "had") == u.release.sha256) return UpdateStep::Found;
        if (u.program_runs || seconds() - u.idle_since < 10) return UpdateStep::Waiting;
    }
    return seconds() < u.next_try ? UpdateStep::Again : UpdateStep::Downloading;
}

void work() {
    Updater &u = self();
    ps4_thread_register();
    ps4_thread_name("updates");
    ps4_kit_set_thread_priority(PS4_PRIO_WEB);  // (below every program's threads)
    load_notes(u);
    remember_release(u);
    if (!noted(u, "part").empty() && noted(u, "part_sha256") == u.release.sha256)
        u.now.done = std::max(0LL, plain_file(std::string(WINEPS4_PKG) + "/" + noted(u, "part")));
    double up_since = -1;
    bool held = false;  // (the last turn left everything for the program that runs)
    while (!u.end) {
        // Nothing to do until the program ends or the desktop says something: no memory taken, no lock, as a thread
        // of this priority may get no core in the middle of it
        if (!u.any_word.exchange(false) && held && u.program_runs) {
            u.idle_since = seconds();
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            continue;
        }
        held = false;
        note_told(u);
        const double t = seconds();
        if (u.program_runs || u.idle_since == 0)
            u.idle_since = t;
        if (u.ready && up_since < 0)
            up_since = t;
        const bool up = up_since >= 0 && t - up_since >= 5, idle = up && !u.program_runs;
        if (u.stop_wanted.exchange(false) && u.found && !u.ready_file) {
            u.forced = false;
            u.kept["stopped"] = u.release.version;
            save_notes(u);
        }
        if (u.download_wanted.exchange(false) && u.found && u.release.problem.empty() && !u.ready_file) {
            u.forced = true;
            u.given_up = u.looked = false;
            u.failures = u.suspects = 0;
            u.next_try = 0;
            u.error.clear();
            u.wanted_error.clear();
            for (const char *key : {"stopped", "had", "bad"})
                u.kept.erase(key);
            save_notes(u);
        }
        if (u.check_wanted.exchange(false)) {
            u.recheck = false;
            check(u, true);
        } else if (u.recheck && (idle || u.forced)) {
            u.recheck = false;
            const bool forced = u.forced;
            const std::string why = u.error;
            check(u, false);
            u.recheck = u.program_runs && !forced;  // (it was left for the program)
            if (u.found && !u.given_up) {
                u.forced = forced;
                u.error = why;
                u.next_try = seconds() + 5;
            }
        } else if (idle && u.by_itself && u.check_on && t >= u.next_check && check_due(std::time(nullptr), number(u, "checked"))) {
            check(u, false);
        }
        if (u.found && u.release.problem.empty() && !u.looked && !u.given_up && (up || u.forced) && !u.end)
            look(u);
        if (u.ready_file && idle && seconds() >= u.next_look) {
            u.next_look = seconds() + 10;
            if (plain_file(package_path(u.release.version)) != u.release.size)  // (deleted, or another file now)
                u.ready_file = u.looked = false, u.now.done = 0;
        }
        const UpdateStep step = where(u);
        if (u.found && step != UpdateStep::Ready && (u.looked || u.given_up || !u.release.problem.empty())) {
            // (one about to download: download says so, once there is room for it)
            if (step == UpdateStep::Waiting && u.program_runs)
                tell(u, "told", "WinePS4 v" + u.release.version + " is out: it downloads to /data/pkg while no program runs");
            else if (step == UpdateStep::Found || step == UpdateStep::Stopped || step == UpdateStep::Failed)
                tell(u, "told", "WinePS4 v" + u.release.version + " is out: see Settings > System > Updates");
        }
        if (step == UpdateStep::Downloading && u.looked && (up || u.forced) && !u.check_wanted) {
            download(u);
            continue;
        }
        publish(u, step == UpdateStep::Downloading ? UpdateStep::Waiting : step);
        held = up && u.now.program_runs && !u.forced;
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    note_told(u);
    u.gone = true;
}

} // namespace

void updates_start(const std::string &running, bool check, bool download) {
    static bool started = false;
    if (started)
        return;
    started = true;
    Updater &u = self();
    u.running = parse_version(running) ? running : "00.00";
    if (u.running[0] == 'v')
        u.running.erase(0, 1);
    u.by_itself = !version_is_none(u.running);
    updates_switches(check, download);
    // (ps4-kit's exit() asks the shell to close the app and runs no atexit function: this is called before)
    ps4_kit_set_exit_hook([](int, void *) { updates_end(false); });
    std::thread(work).detach();
}

void updates_switches(bool check, bool download) {
    self().check_on = check;
    self().download_on = download;
    self().any_word = true;
}

void updates_turn(bool ready, bool program_runs) {
    self().ready = ready;
    self().program_runs = program_runs;
}

void updates_check_now() {
    self().check_wanted = true;
    self().any_word = true;
}

void updates_download_now() {
    self().stop_wanted = false;
    self().download_wanted = true;
    self().any_word = true;
}

void updates_stop_download() {
    self().download_wanted = false;
    self().stop_wanted = true;
    self().any_word = true;
}

UpdateStatus updates_status() {
    static UpdateStatus last;  // (the desktop's thread alone; the thread of low priority may hold the lock)
    Updater &u = self();
    if (u.lock.try_lock()) {
        last = u.shown;
        u.lock.unlock();
    }
    return last;
}

unsigned updates_serial() { return self().serial; }

bool updates_message(std::string &text) {
    Updater &u = self();
    if (!u.lock.try_lock())
        return false;
    const bool any = !u.messages.empty();
    if (any) {
        text = u.messages.front().text;
        u.told.push_back(std::move(u.messages.front()));
        u.messages.pop_front();
        u.any_told = u.any_word = true;
    }
    u.lock.unlock();
    return any;
}

void updates_end(bool files_go) {
    Updater &u = self();
    if (files_go)
        u.files_go = true;
    u.end = true;
    if (u.running.empty())
        return;  // (never started)
    for (int i = 0; i < 300 && !u.gone; i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    if (files_go && u.gone)
        forget_part(u);
}

} // namespace shell
