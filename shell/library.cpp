// WinePS4's Library (library.h): its list and its covers. Nothing here goes to the internet: the
// covers are Steam's own (the pictures its client keeps for its library, appcache/librarycache), ones
// the user puts in /data/WinePS4/covers or next to a program, else the program's icon on a tile.
#include "library.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <iterator>
#include <map>
#include <mutex>
#include <set>

#include <dirent.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

#include "exeicon.h"
#include "picture.h"

namespace shell {

const char *const LIBRARY_COVERS = "/data/WinePS4/covers";

namespace {

const char *const LIBRARY_FILE = "/data/WinePS4/library.txt";
const char *const RECENT = "/data/WinePS4/recent.txt";
const char *const DRIVE_C = "/data/WinePS4/prefix/drive_c";

std::string lower(std::string s) {
    for (char &c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string base_name(const std::string &path) {
    const size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string folder_of(const std::string &path) {
    const size_t slash = path.find_last_of('/');
    return slash == 0 || slash == std::string::npos ? "/" : path.substr(0, slash);
}

std::string stem(const std::string &name) {
    const size_t dot = name.find_last_of('.');
    return dot == std::string::npos || dot == 0 ? name : name.substr(0, dot);
}

bool ends_with(const std::string &s, const char *suffix) {
    const size_t n = std::strlen(suffix);
    return s.size() >= n && lower(s.substr(s.size() - n)) == suffix;
}

bool contains(const std::string &s, const char *part) { return s.find(part) != std::string::npos; }

long long file_time(const std::string &path) {
    struct stat st{};
    return stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) ? static_cast<long long>(st.st_mtime) : -1;
}

bool is_file(const std::string &path) { return file_time(path) >= 0; }

bool is_dir(const std::string &path) {
    struct stat st{};
    return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

std::vector<std::string> read_lines(const char *path) {
    std::vector<std::string> lines;
    if (FILE *f = std::fopen(path, "r")) {
        char line[2048];
        while (std::fgets(line, sizeof line, f)) {
            std::string s = line;
            while (!s.empty() && (s.back() == '\n' || s.back() == '\r'))
                s.pop_back();
            if (!s.empty())
                lines.push_back(s);
        }
        std::fclose(f);
    }
    return lines;
}

std::vector<std::string> split_tabs(const std::string &line) {
    std::vector<std::string> parts;
    for (size_t at = 0;;) {
        const size_t tab = line.find('\t', at);
        parts.push_back(line.substr(at, tab == std::string::npos ? std::string::npos : tab - at));
        if (tab == std::string::npos)
            return parts;
        at = tab + 1;
    }
}

// --- library.txt: what the user changed -----------------------------------------------------------
// program<TAB>path       a program in the Library (added by hand, or run before: recent.txt)
// hidden<TAB>key         removed from it (its files stay)
// title<TAB>key<TAB>name the user's own name for it
// played<TAB>key<TAB>t   when it was last started (Unix time)
// start<TAB>key<TAB>nosteam   (v01.23) a Steam game Cross starts without Steam
// exe<TAB>key<TAB>path        (v01.23) the program a Steam game's Start without Steam runs

struct Saved {
    std::vector<std::string> programs;
    std::set<std::string> hidden;
    std::map<std::string, std::string> titles;
    std::map<std::string, long long> played;
    std::map<std::string, std::string> start, exe;
};

Saved read_saved() {
    Saved s;
    for (const std::string &line : read_lines(LIBRARY_FILE)) {
        const std::vector<std::string> p = split_tabs(line);
        if (p[0] == "program" && p.size() >= 2 && !p[1].empty()) {
            if (std::find(s.programs.begin(), s.programs.end(), p[1]) == s.programs.end())
                s.programs.push_back(p[1]);
        } else if (p[0] == "hidden" && p.size() >= 2) {
            s.hidden.insert(p[1]);
        } else if (p[0] == "title" && p.size() >= 3) {
            s.titles[p[1]] = p[2];
        } else if (p[0] == "played" && p.size() >= 3) {
            s.played[p[1]] = std::atoll(p[2].c_str());
        } else if ((p[0] == "start" || p[0] == "exe") && p.size() >= 3 && !p[2].empty()) {
            (p[0] == "start" ? s.start : s.exe)[p[1]] = p[2];
        }
    }
    return s;
}

// (written whole to a file beside it, then put in its place: a crash midway leaves the old one)
void write_saved(const Saved &s) {
    const std::string temp = std::string(LIBRARY_FILE) + ".new";
    FILE *f = std::fopen(temp.c_str(), "w");
    if (!f)
        return;
    std::fprintf(f, "# WinePS4's Library: programs in it, ones removed from it, names given, when each was last started\n");
    for (const std::string &p : s.programs)
        std::fprintf(f, "program\t%s\n", p.c_str());
    for (const std::string &k : s.hidden)
        std::fprintf(f, "hidden\t%s\n", k.c_str());
    for (const auto &[k, t] : s.titles)
        std::fprintf(f, "title\t%s\t%s\n", k.c_str(), t.c_str());
    for (const auto &[k, t] : s.played)
        std::fprintf(f, "played\t%s\t%lld\n", k.c_str(), t);
    for (const auto &[k, v] : s.start)
        std::fprintf(f, "start\t%s\t%s\n", k.c_str(), v.c_str());
    for (const auto &[k, v] : s.exe)
        std::fprintf(f, "exe\t%s\t%s\n", k.c_str(), v.c_str());
    const bool ok = std::fflush(f) == 0;
    std::fclose(f);
    if (ok)
        std::rename(temp.c_str(), LIBRARY_FILE);
    else
        unlink(temp.c_str());
}

// Programs run before that aren't games: installers, Windows' and Steam's own tools
bool not_a_game(const std::string &path) {
    const std::string l = lower(path), name = base_name(l);
    if (l.rfind("/app0/", 0) == 0 || l.rfind(lower(DRIVE_C) + "/windows/", 0) == 0 ||
        (l.rfind(lower(DRIVE_C) + "/program files (x86)/steam/", 0) == 0 && !contains(l, "/steamapps/")))
        return true;
    for (const char *part : {"setup", "install", "unins", "redist", "dxsetup", "dxweb", "directx", "dotnet", "crashreport",
                             "crashhandler", "errorreporter", "updater", "vc_redist"})
        if (contains(name, part))
            return true;
    for (const char *exact : {"steam.exe", "steamwebhelper.exe", "steamservice.exe", "explorer.exe", "cmd.exe", "notepad.exe",
                              "regedit.exe", "winecfg.exe", "control.exe", "taskmgr.exe", "msiexec.exe", "start.exe",
                              "wineconsole.exe", "iexplore.exe", "winver.exe"})
        if (name == exact)
            return true;
    return false;
}

// --- titles ---------------------------------------------------------------------------------------

bool generic_folder(const std::string &name) {
    const std::string l = lower(name);
    for (const char *g : {"bin", "binaries", "bin32", "bin64", "win32", "win64", "x86", "x64", "x86_64", "amd64", "win", "windows",
                          "release", "retail", "shipping", "common", "game", "games", "program files", "program files (x86)",
                          "drive_c", "wineps4", "data", "app", "application", "system", "system32", "/"})
        if (l == g)
            return true;
    return l.empty();
}

// a name a program's version resource gives that says what it is (not "Microsoft Windows", an engine's)
bool telling_name(const std::string &t) {
    if (t.size() < 2 || t.size() > 60)
        return false;
    const std::string l = lower(t);
    for (const char *part : {"microsoft", "windows", "unity", "unreal", "engine", "launcher", "setup", "install", "directx", "wine"})
        if (contains(l, part))
            return false;
    for (const char *exact : {"game", "app", "main", "client", "default", "steam", "application", "program"})
        if (l == exact)
            return false;
    return true;
}

// A program's title: the name its version resource gives (read once), else its folder's name when
// that says more than "bin", else its file's name without .exe
std::string program_title(const std::string &path) {
    static std::map<std::string, std::pair<long long, std::string>> known;
    const long long t = file_time(path);
    auto it = known.find(path);
    if (it != known.end() && it->second.first == t)
        return it->second.second;
    const std::string name = base_name(path);
    std::string title;
    if (ends_with(name, ".exe")) {
        title = exe_title(path);
        // (some write a trademark sign after it: Windows' Explorer shows it, a cover's title needn't)
        for (const char *mark : {"\xc2\xae", "\xe2\x84\xa2", "(R)", "(TM)", "(tm)"})
            for (size_t at; (at = title.find(mark)) != std::string::npos;)
                title.erase(at, std::strlen(mark));
        while (!title.empty() && title.back() == ' ')
            title.pop_back();
        if (!telling_name(title))
            title.clear();
    }
    if (title.empty() && !ends_with(name, ".lnk") && !ends_with(name, ".url")) {
        const std::string folder = folder_of(path);
        if (folder != DRIVE_C && folder != "/data/WinePS4" && !generic_folder(base_name(folder)))
            title = base_name(folder);
    }
    if (title.empty())
        title = stem(name);
    if (known.size() > 256)
        known.clear();
    known[path] = {t, title};
    return title;
}

// --- covers on the disk ---------------------------------------------------------------------------

const char *const PICTURE_EXTS[] = {".jpg", ".jpeg", ".png", ".webp", ".bmp"};

// a name as a file's: without the characters Windows doesn't allow in one
std::string file_safe(std::string s) {
    for (char &c : s)
        if (std::strchr("\\/:*?\"<>|", c))
            c = ' ';
    std::string out;
    for (char c : s)
        if (!(c == ' ' && (out.empty() || out.back() == ' ')))
            out += c;
    while (!out.empty() && out.back() == ' ')
        out.pop_back();
    return out;
}

// The user's own cover for it: in /data/WinePS4/covers by any of its names, or next to its program
std::string custom_cover(const std::vector<std::string> &names, const std::string &folder) {
    for (const std::string &n : names) {
        if (n.empty())
            continue;
        for (const std::string &variant : {n, file_safe(n)})
            for (const char *ext : PICTURE_EXTS) {
                const std::string p = std::string(LIBRARY_COVERS) + "/" + variant + ext;
                if (is_file(p))
                    return p;
            }
    }
    if (!folder.empty())
        for (const char *ext : PICTURE_EXTS) {
            const std::string p = folder + "/cover" + ext;
            if (is_file(p))
                return p;
        }
    return {};
}

// Steam's pictures for a game: librarycache/<appid>/<name> (2024's client), librarycache/<appid>_<name>
// (older ones), or in a folder under librarycache/<appid> (a language's)
std::string steam_art(const std::string &cache, const std::string &appid, const char *const *names, size_t count) {
    const std::string dir = cache + "/" + appid;
    for (size_t i = 0; i < count; i++) {
        if (is_file(dir + "/" + names[i]))
            return dir + "/" + names[i];
        if (is_file(cache + "/" + appid + "_" + names[i]))
            return cache + "/" + appid + "_" + names[i];
    }
    if (DIR *d = opendir(dir.c_str())) {
        std::string found;
        while (dirent *e = readdir(d)) {
            if (e->d_name[0] == '.')
                continue;
            for (size_t i = 0; i < count && found.empty(); i++)
                if (is_file(dir + "/" + e->d_name + "/" + names[i]))
                    found = dir + "/" + e->d_name + "/" + names[i];
            if (!found.empty())
                break;
        }
        closedir(d);
        return found;
    }
    return {};
}

// --- Steam ----------------------------------------------------------------------------------------

// A VDF file's (Steam's app manifests, libraryfolders.vdf) quoted pairs, with how deep in braces each is
struct VdfPair {
    int depth;
    std::string key, value;
};

std::vector<VdfPair> read_vdf(const std::string &path) {
    std::vector<VdfPair> pairs;
    int depth = 0;
    for (const std::string &line : read_lines(path.c_str())) {
        std::vector<std::string> quoted;
        for (size_t i = 0; i < line.size(); i++) {
            if (line[i] == '{')
                depth++;
            else if (line[i] == '}')
                depth--;
            else if (line[i] == '"') {
                std::string s;
                for (i++; i < line.size() && line[i] != '"'; i++) {
                    if (line[i] == '\\' && i + 1 < line.size())
                        i++;  // (\\ is one backslash, \" a quote)
                    s += line[i];
                }
                quoted.push_back(s);
            }
        }
        if (quoted.size() == 2)
            pairs.push_back({depth, quoted[0], quoted[1]});
    }
    return pairs;
}

std::string vdf_get(const std::vector<VdfPair> &pairs, const char *key, int depth = 1) {
    for (const VdfPair &p : pairs)
        if (p.depth == depth && lower(p.key) == lower(key))
            return p.value;
    return {};
}

// The icons Steam's desktop shortcuts name (steam://rungameid/<appid>), by appid
std::map<std::string, std::string> shortcut_icons(PathResolver resolve) {
    std::map<std::string, std::string> icons;
    const char *user = std::getenv("USER");
    const std::string desktop = std::string(DRIVE_C) + "/users/" + (user ? user : "ps4") + "/Desktop";
    DIR *d = opendir(desktop.c_str());
    if (!d)
        return icons;
    while (dirent *e = readdir(d)) {
        if (!ends_with(e->d_name, ".url"))
            continue;
        std::string url, icon;
        for (const std::string &line : read_lines((desktop + "/" + e->d_name).c_str())) {
            const std::string l = lower(line);
            if (l.rfind("url=", 0) == 0)
                url = line.substr(4);
            else if (l.rfind("iconfile=", 0) == 0)
                icon = line.substr(9);
        }
        const size_t at = lower(url).find("rungameid/");
        if (at != std::string::npos && !icon.empty())
            icons[url.substr(at + 10)] = resolve(icon);
    }
    closedir(d);
    return icons;
}

// The largest program at the top of a game's folder (its own, most likely): its icon for a tile
std::string main_program(const std::string &folder) {
    std::string best;
    long long best_size = -1;
    if (DIR *d = opendir(folder.c_str())) {
        while (dirent *e = readdir(d)) {
            const std::string name = e->d_name;
            if (!ends_with(name, ".exe") || not_a_game(folder + "/" + name))
                continue;
            struct stat st{};
            if (stat((folder + "/" + name).c_str(), &st) == 0 && st.st_size > best_size)
                best = folder + "/" + name, best_size = st.st_size;
        }
        closedir(d);
    }
    return best;
}

const char *const STEAM_TALL[] = {"library_600x900.jpg", "library_600x900_2x.jpg", "library_capsule.jpg"};
const char *const STEAM_WIDE[] = {"header.jpg", "library_header.jpg"};

} // namespace

bool library_accepts(const std::string &path) {
    const std::string l = lower(path);
    return ends_with(l, ".exe") || ends_with(l, ".lnk") || ends_with(l, ".bat") || ends_with(l, ".cmd") || ends_with(l, ".com");
}

std::vector<LibraryItem> library_scan(PathResolver resolve) {
    Saved saved = read_saved();
    bool changed = false;
    std::vector<LibraryItem> items;
    const long long now = static_cast<long long>(std::time(nullptr));

    // Steam's games: an app manifest in each of its library folders (steamapps/libraryfolders.vdf)
    const std::string steam = resolve("C:\\Program Files (x86)\\Steam");
    std::vector<std::string> libraries;
    if (is_dir(steam)) {
        libraries.push_back(steam);
        for (const VdfPair &p : read_vdf(steam + "/steamapps/libraryfolders.vdf"))
            if (lower(p.key) == "path" && !p.value.empty()) {
                const std::string dir = resolve(p.value);
                if (is_dir(dir) && std::find(libraries.begin(), libraries.end(), dir) == libraries.end())
                    libraries.push_back(dir);
            }
    }
    std::vector<std::string> steam_folders;  // the games' own folders (lower case), where recent programs may be
    std::map<std::string, std::string> icons;
    bool icons_read = false;
    for (const std::string &lib : libraries) {
        const std::string apps = lib + "/steamapps";
        DIR *d = opendir(apps.c_str());
        if (!d)
            continue;
        std::vector<std::string> manifests;
        while (dirent *e = readdir(d)) {
            const std::string name = e->d_name;
            if (name.rfind("appmanifest_", 0) == 0 && ends_with(name, ".acf"))
                manifests.push_back(apps + "/" + name);
        }
        closedir(d);
        for (const std::string &m : manifests) {
            const std::vector<VdfPair> acf = read_vdf(m);
            LibraryItem it;
            it.appid = vdf_get(acf, "appid");
            const std::string name = vdf_get(acf, "name"), installdir = vdf_get(acf, "installdir");
            const long long flags = std::atoll(vdf_get(acf, "StateFlags").c_str());
            if (it.appid.empty() || name.empty() || installdir.empty())
                continue;
            it.folder = resolve(apps + "/common/" + installdir);
            steam_folders.push_back(lower(it.folder) + "/");
            // (4: fully installed; the Steamworks redistributables aren't a game)
            if (!(flags & 4) || it.appid == "228980" || contains(lower(name), "redistributable"))
                continue;
            it.key = "steam:" + it.appid;
            if (saved.hidden.count(it.key))
                continue;
            it.manifest = m;
            it.title = saved.titles.count(it.key) ? saved.titles[it.key] : name;
            it.detail = saved.start.count(it.key) && saved.start[it.key] == "nosteam" ? "Steam, starts without Steam" : "Steam";
            const auto mine = saved.played.find(it.key);
            it.played = std::max(std::atoll(vdf_get(acf, "LastPlayed").c_str()), mine == saved.played.end() ? 0ll : mine->second);
            const std::string cache = steam + "/appcache/librarycache";
            it.cover = custom_cover({it.appid, name, it.title}, it.folder);
            if (it.cover.empty())
                it.cover = steam_art(cache, it.appid, STEAM_TALL, std::size(STEAM_TALL));
            if (it.cover.empty()) {  // (a game with no 2:3 picture: its wide one)
                it.cover = steam_art(cache, it.appid, STEAM_WIDE, std::size(STEAM_WIDE));
                it.cover_wide = !it.cover.empty();
            }
            if (!icons_read)
                icons = shortcut_icons(resolve), icons_read = true;
            it.icon = icons.count(it.appid) && is_file(icons[it.appid]) ? icons[it.appid] : main_program(it.folder);
            items.push_back(it);
        }
    }
    std::sort(steam_folders.begin(), steam_folders.end());
    steam_folders.erase(std::unique(steam_folders.begin(), steam_folders.end()), steam_folders.end());
    const auto in_steam_game = [&](const std::string &path) {
        const std::string l = lower(path);
        return std::any_of(steam_folders.begin(), steam_folders.end(), [&](const std::string &f) { return l.rfind(f, 0) == 0; });
    };

    // programs run before (recent.txt, the latest first): kept in library.txt from then on, their time
    // when first seen recent.txt's (when the latest of them ran), one second apart in its order
    const std::vector<std::string> recent = read_lines(RECENT);
    const long long recent_time = std::max(0ll, file_time(RECENT));
    for (size_t i = 0; i < recent.size(); i++) {
        const std::string &path = recent[i];
        if (!library_accepts(path) || not_a_game(path) || in_steam_game(path) || saved.hidden.count(path) || !is_file(path))
            continue;
        if (std::find(saved.programs.begin(), saved.programs.end(), path) == saved.programs.end()) {
            saved.programs.push_back(path);
            if (!saved.played.count(path))
                saved.played[path] = (recent_time ? recent_time : now) - static_cast<long long>(i);
            changed = true;
        }
    }
    for (const std::string &path : saved.programs) {
        if (saved.hidden.count(path) || !is_file(path))
            continue;  // (a program since deleted: kept in library.txt, not shown)
        LibraryItem it;
        it.key = it.path = it.icon = path;
        it.folder = folder_of(path);
        it.title = saved.titles.count(path) ? saved.titles[path] : program_title(path);
        it.detail = base_name(path);
        it.played = saved.played.count(path) ? saved.played[path] : 0;
        it.cover = custom_cover({stem(base_name(path)), program_title(path), it.title}, it.folder);
        items.push_back(it);
    }
    for (LibraryItem &it : items)
        if (!it.cover.empty())
            it.cover_time = file_time(it.cover);
    if (changed)
        write_saved(saved);
    std::stable_sort(items.begin(), items.end(), [](const LibraryItem &a, const LibraryItem &b) {
        if (a.played != b.played)
            return a.played > b.played;
        return lower(a.title) < lower(b.title);
    });
    return items;
}

void library_add(const std::string &path) {
    Saved s = read_saved();
    s.hidden.erase(path);
    if (std::find(s.programs.begin(), s.programs.end(), path) == s.programs.end())
        s.programs.push_back(path);
    s.played[path] = static_cast<long long>(std::time(nullptr));  // (first in the list)
    write_saved(s);
}

void library_remove(const std::string &key) {
    Saved s = read_saved();
    s.hidden.insert(key);
    write_saved(s);
}

void library_unhide_all() {
    Saved s = read_saved();
    s.hidden.clear();
    write_saved(s);
}

int library_hidden_count() { return static_cast<int>(read_saved().hidden.size()); }

void library_rename(const std::string &key, const std::string &title) {
    Saved s = read_saved();
    if (title.empty())
        s.titles.erase(key);
    else
        s.titles[key] = title;
    write_saved(s);
}

std::string library_choice(const std::string &what, const std::string &key) {
    const Saved s = read_saved();
    const auto &map = what == "start" ? s.start : s.exe;
    const auto it = map.find(key);
    return it == map.end() ? std::string() : it->second;
}

void library_choose(const std::string &what, const std::string &key, const std::string &value) {
    Saved s = read_saved();
    auto &map = what == "start" ? s.start : s.exe;
    if (value.empty())
        map.erase(key);
    else
        map[key] = value;
    write_saved(s);
}

void library_played(const std::string &key) {
    Saved s = read_saved();
    // (a program run from Files or Start that's in the Library goes first in it too)
    if (key.rfind("steam:", 0) != 0 && std::find(s.programs.begin(), s.programs.end(), key) == s.programs.end())
        return;
    s.played[key] = static_cast<long long>(std::time(nullptr));
    write_saved(s);
}

// --- the covers' thread ---------------------------------------------------------------------------

namespace {

struct CoverJob {
    std::string key, path;
    bool wide = false;
    int width = 0, height = 0;
};
struct CoverDone {
    ps4ui::Image image;  // empty: none could be made
    ps4ui::Color tint;
};

// (never destroyed: exit() runs the static destructors while the thread waits on these)
std::mutex &covers_lock = *new std::mutex;
std::condition_variable &covers_wake = *new std::condition_variable;
std::map<std::string, CoverDone> &covers_done = *new std::map<std::string, CoverDone>;
std::set<std::string> &covers_asked = *new std::set<std::string>;
std::deque<CoverJob> &covers_wanted = *new std::deque<CoverJob>;
std::atomic<bool> covers_new{false};

constexpr int CORNER = 12;

// The cover as a width x height tile: a 2:3 picture cut to fit (cover()); a wide banner across the
// middle of a darkened, enlarged copy of itself. Its corners rounded in its alpha; tint: its average
// colour (the Library's background takes it from the chosen tile)
CoverDone make_cover(const CoverJob &job) {
    CoverDone done;
    Picture pic;
    std::string why;
    if (!load_picture(job.path, pic, why) || pic.width <= 0 || pic.height <= 0)
        return done;
    const int w = job.width, h = job.height;
    ps4ui::Image &img = done.image;
    img.width = w, img.height = h;
    img.pixels.assign(static_cast<size_t>(w) * h, 0xff000000u);
    cover(pic, w, h, img.pixels.data());
    if (job.wide) {
        for (uint32_t &p : img.pixels)  // (a third of its brightness)
            p = ((p & 0xff) / 3) | ((((p >> 8) & 0xff) / 3) << 8) | ((((p >> 16) & 0xff) / 3) << 16) | 0xff000000u;
        const int bh = std::clamp(static_cast<int>(static_cast<long long>(w) * pic.height / pic.width), 1, h);
        std::vector<uint32_t> band(static_cast<size_t>(w) * bh);
        cover(pic, w, bh, band.data());
        const int top = std::max(0, (h - bh) / 2 - h / 8);
        for (int y = 0; y < bh && top + y < h; y++)
            std::memcpy(&img.pixels[static_cast<size_t>(top + y) * w], &band[static_cast<size_t>(y) * w], static_cast<size_t>(w) * 4);
    }
    uint64_t sum[3] = {};
    for (const uint32_t p : img.pixels)
        sum[0] += p & 0xff, sum[1] += (p >> 8) & 0xff, sum[2] += (p >> 16) & 0xff;
    const uint64_t n = img.pixels.size();
    done.tint = ps4ui::Color{static_cast<uint8_t>(sum[0] / n), static_cast<uint8_t>(sum[1] / n), static_cast<uint8_t>(sum[2] / n), 255};
    // the rounded corners: each corner pixel's alpha, how much of it lies inside the arc
    for (int y = 0; y < CORNER; y++)
        for (int x = 0; x < CORNER; x++) {
            float covered = 0;
            for (int s = 0; s < 16; s++) {
                const float dx = CORNER - (x + (s % 4 + 0.5f) / 4), dy = CORNER - (y + (s / 4 + 0.5f) / 4);
                covered += dx * dx + dy * dy <= CORNER * CORNER ? 1.f : 0.f;
            }
            const uint32_t a = static_cast<uint32_t>(covered / 16 * 255 + 0.5f);
            for (const auto &[cx, cy] : {std::pair{x, y}, std::pair{w - 1 - x, y}, std::pair{x, h - 1 - y}, std::pair{w - 1 - x, h - 1 - y}}) {
                uint32_t &p = img.pixels[static_cast<size_t>(cy) * w + cx];
                p = (p & 0x00ffffffu) | (a << 24);
            }
        }
    return done;
}

void *cover_thread(void *) {
    ps4ui::set_serial(true);  // (the canvas's threads are the desktop's)
    for (;;) {
        CoverJob job;
        {
            std::unique_lock lock(covers_lock);
            covers_wake.wait(lock, [] { return !covers_wanted.empty(); });
            job = covers_wanted.front();
            covers_wanted.pop_front();
        }
        CoverDone done = make_cover(job);
        std::lock_guard lock(covers_lock);
        if (covers_asked.count(job.key)) {  // (not dropped meanwhile)
            covers_done[job.key] = std::move(done);
            covers_new = true;
        }
    }
    return nullptr;
}

std::string cover_key(const LibraryItem &item, int width, int height) {
    return item.cover + "|" + std::to_string(item.cover_time) + "|" + std::to_string(width) + "x" + std::to_string(height) +
           (item.cover_wide ? "w" : "");
}

} // namespace

const ps4ui::Image *library_cover(const LibraryItem &item, int width, int height, ps4ui::Color *tint) {
    if (item.cover.empty())
        return nullptr;
    static bool started = false;
    if (!started) {
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, 1 << 20);  // (FFmpeg's decoders, for a WebP cover)
        pthread_t thread;
        if (pthread_create(&thread, &attr, cover_thread, nullptr) == 0)
            pthread_detach(thread);
        pthread_attr_destroy(&attr);
        started = true;
    }
    const std::string key = cover_key(item, width, height);
    std::lock_guard lock(covers_lock);
    auto it = covers_done.find(key);
    if (it != covers_done.end()) {
        if (it->second.image.empty())
            return nullptr;
        if (tint)
            *tint = it->second.tint;
        return &it->second.image;
    }
    if (covers_asked.insert(key).second) {
        covers_wanted.push_back(CoverJob{key, item.cover, item.cover_wide, width, height});
        covers_wake.notify_one();
    }
    return nullptr;
}

bool library_covers_changed() { return covers_new.exchange(false); }

void library_covers_trim(const std::vector<LibraryItem> &keep) {
    std::set<std::string> prefixes;
    for (const LibraryItem &it : keep)
        if (!it.cover.empty())
            prefixes.insert(it.cover + "|" + std::to_string(it.cover_time) + "|");
    const auto kept = [&](const std::string &key) { return prefixes.count(key.substr(0, key.rfind('|') + 1)) > 0; };
    std::lock_guard lock(covers_lock);
    for (auto it = covers_done.begin(); it != covers_done.end();)
        it = kept(it->first) ? std::next(it) : covers_done.erase(it);
    for (auto it = covers_asked.begin(); it != covers_asked.end();)
        it = kept(*it) || std::any_of(covers_wanted.begin(), covers_wanted.end(), [&](const CoverJob &j) { return j.key == *it; })
                 ? std::next(it) : covers_asked.erase(it);
}

} // namespace shell
