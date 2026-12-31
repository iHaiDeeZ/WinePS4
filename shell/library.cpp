// WinePS4's Library (library.h): its list and its covers. The covers are ones the user puts in
// /data/WinePS4/covers or next to a program, Steam's own (the pictures its client keeps for its library,
// appcache/librarycache), ones found on the internet (v01.65, coverart.h), else a picture made of the program's icon.
#include "library.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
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

#include "coverart.h"
#include "exeicon.h"
#include "picture.h"

extern "C" void ps4_kit_set_thread_priority(int priority);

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
const char *const STEAM_BACKGROUND[] = {"library_hero.jpg", "library_hero_2x.jpg"};

// (v01.65) The user's own background for a game: its cover's name with "-background" after it
std::string custom_background(std::vector<std::string> names, const std::string &folder) {
    for (std::string &n : names)
        if (!n.empty())
            n += "-background";
    const std::string mine = custom_cover(names, "");
    if (mine.empty() && !folder.empty())
        for (const char *ext : PICTURE_EXTS)
            if (is_file(folder + "/background" + ext))
                return folder + "/background" + ext;
    return mine;
}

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
            if (it.cover.empty())
                it.cover = art_cover(it.appid, name);
            if (it.cover.empty())  // (a game with no 2:3 picture: its wide one)
                it.cover = steam_art(cache, it.appid, STEAM_WIDE, std::size(STEAM_WIDE));
            it.background = custom_background({it.appid, name, it.title}, it.folder);
            if (it.background.empty())
                it.background = steam_art(cache, it.appid, STEAM_BACKGROUND, std::size(STEAM_BACKGROUND));
            if (it.background.empty())
                it.background = art_background(it.appid, name);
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
        const std::vector<std::string> names = {stem(base_name(path)), program_title(path), it.title};
        it.cover = custom_cover(names, it.folder);
        if (it.cover.empty())
            it.cover = art_cover("", it.title);
        it.background = custom_background(names, it.folder);
        if (it.background.empty())
            it.background = art_background("", it.title);
        items.push_back(it);
    }
    for (LibraryItem &it : items) {
        if (!it.cover.empty())
            it.cover_time = file_time(it.cover);
        if (!it.background.empty())
            it.background_time = file_time(it.background);
    }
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

bool library_fill_art(std::vector<LibraryItem> &items) {
    bool some = false;
    for (LibraryItem &it : items) {
        if (it.cover.empty() || ends_with(it.cover, "header.jpg"))
            if (const std::string came = art_cover(it.appid, it.title); !came.empty())
                it.cover = came, it.cover_time = file_time(came), some = true;
        if (it.background.empty())
            if (const std::string came = art_background(it.appid, it.title); !came.empty())
                it.background = came, it.background_time = file_time(came), some = true;
    }
    return some;
}

void library_want_art(const std::vector<LibraryItem> &items) {
    std::vector<ArtWanted> list;
    for (const LibraryItem &it : items)
        // (a cover next to one the user or Steam gave isn't looked for; a wide one from Steam's cache is still replaced)
        if (it.cover.empty() || it.background.empty() || ends_with(it.cover, "header.jpg"))
            list.push_back(ArtWanted{it.appid, it.title, it.cover.empty() || ends_with(it.cover, "header.jpg")});
    art_want(std::move(list));
}

// --- the covers' thread ---------------------------------------------------------------------------

namespace {

using ps4ui::Color;
using ps4ui::Image;

struct CoverJob {
    enum Kind { Cover, Tile, Backdrop } kind = Cover;
    std::string key, cover, background, icon, title;
    int width = 0, height = 0;
};
struct CoverDone {
    std::shared_ptr<const Image> image;  // empty: none could be made
    uint64_t used = 0;                   // (the look it was last asked for in)
};

// (never destroyed: exit() runs the static destructors while the thread waits on these)
std::mutex &covers_lock = *new std::mutex;
std::condition_variable &covers_wake = *new std::condition_variable;
std::map<std::string, CoverDone> &covers_done = *new std::map<std::string, CoverDone>;
std::set<std::string> &covers_asked = *new std::set<std::string>;
std::deque<CoverJob> &covers_wanted = *new std::deque<CoverJob>;
std::atomic<bool> covers_new{false};
uint64_t covers_look = 1;  // (one more at each library_covers_changed)

constexpr float CORNER = 12;
constexpr size_t COVERS_KEPT = 90, BACKDROPS_KEPT = 3;  // (a tile is about 0.4 MB, a backdrop 8)
constexpr int BACK_W = 1920, BACK_H = 1080;
constexpr float BOTTOM[3] = {6, 8, 12};                 // the screen's lowest rows

float smooth(float a, float b, float x) {  // 0 up to a, 1 from b on
    const float t = std::clamp((x - a) / (b - a), 0.f, 1.f);
    return t * t * (3 - 2 * t);
}

// Halved while it is more than twice as large as needed: cover() then looks at every pixel that is left
void shrink_near(Picture &p, int width, int height) {
    while (p.width >= 2 * width && p.height >= 2 * height && p.width > 3 && p.height > 3) {
        const int w = p.width / 2, h = p.height / 2;
        std::vector<uint32_t> out(static_cast<size_t>(w) * h);
        for (int y = 0; y < h; y++) {
            const uint32_t *a = &p.pixels[static_cast<size_t>(2 * y) * p.width], *b = a + p.width;
            for (int x = 0; x < w; x++, a += 2, b += 2) {
                const uint32_t rb = (a[0] & 0xff00ff) + (a[1] & 0xff00ff) + (b[0] & 0xff00ff) + (b[1] & 0xff00ff) + 0x20002;
                const uint32_t g = ((a[0] >> 8) & 0xff) + ((a[1] >> 8) & 0xff) + ((b[0] >> 8) & 0xff) + ((b[1] >> 8) & 0xff) + 2;
                out[static_cast<size_t>(y) * w + x] = ((rb >> 2) & 0xff00ff) | ((g >> 2) << 8) | 0xff000000u;
            }
        }
        p.pixels.swap(out);
        p.width = w, p.height = h;
    }
}

// The average colour of a picture's lively pixels (grey ones count little, black and white ones less): what a
// program's icon is remembered by. Straight alpha.
std::array<float, 3> lively_colour(const Image &img) {
    double sum[3] = {}, all = 0;
    for (const uint32_t p : img.pixels) {
        const float r = p & 0xff, g = (p >> 8) & 0xff, b = (p >> 16) & 0xff, a = p >> 24;
        const float top = std::max({r, g, b}), low = std::min({r, g, b});
        const float weight = a / 255 * (0.02f + (top > 0 ? (top - low) / top : 0) * top / 255);
        sum[0] += r * weight, sum[1] += g * weight, sum[2] += b * weight, all += weight;
    }
    if (all < 1e-3)
        return {70, 84, 110};
    return {static_cast<float>(sum[0] / all), static_cast<float>(sum[1] / all), static_cast<float>(sum[2] / all)};
}

// The colour at a brightness of its own (its largest part), a very grey one a little bluer
std::array<float, 3> at_brightness(std::array<float, 3> c, float top) {
    const float most = std::max({c[0], c[1], c[2], 1.f}), least = std::min({c[0], c[1], c[2]});
    if (most - least < 24)
        c = {most * 0.80f, most * 0.88f, most};
    const float k = top / std::max({c[0], c[1], c[2], 1.f});
    return {c[0] * k, c[1] * k, c[2] * k};
}

uint32_t packed(float r, float g, float b) {
    const auto part = [](float v) { return static_cast<uint32_t>(std::clamp(v + 0.5f, 0.f, 255.f)); };
    return part(r) | (part(g) << 8) | (part(b) << 16) | 0xff000000u;
}

// A program with no cover: its icon, large, over a glow of the icon's own colours, its title under it
bool icon_tile(const CoverJob &job, Image &img) {
    const int w = img.width, h = img.height;
    Image icon = job.icon.empty() ? Image{} : file_icon(job.icon, 256);
    const std::array<float, 3> tone = icon.empty() ? std::array<float, 3>{70, 96, 140} : lively_colour(icon);
    const std::array<float, 3> high = at_brightness(tone, 150), low = at_brightness(tone, 30);
    const float cx = w / 2.f, cy = h * 0.37f, reach = w * 0.95f;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            // from the middle of the icon outwards, and darker towards the title
            const float d = std::hypot(x + 0.5f - cx, (y + 0.5f - cy) * 0.85f) / reach;
            const float k = (1 - smooth(0, 1, d)) * (1 - 0.75f * smooth(h * 0.52f, h * 0.86f, static_cast<float>(y)));
            img.pixels[static_cast<size_t>(y) * w + x] = packed(low[0] + (high[0] - low[0]) * k, low[1] + (high[1] - low[1]) * k,
                                                                low[2] + (high[2] - low[2]) * k);
        }
    ps4ui::Canvas c(w, h);
    std::memcpy(c.data(), img.pixels.data(), img.pixels.size() * 4);
    if (!icon.empty()) {
        ps4ui::premultiply(icon);
        const float size = w * 0.56f;
        // (its shadow: the icon in black, softly, by being drawn a few times around)
        Image dark = icon;
        for (uint32_t &p : dark.pixels)
            p &= 0xff000000u;
        for (int k = 0; k < 8; k++)
            c.blit_scaled(dark, cx + 5 * std::cos(k * 0.785f), cy + 6 + 5 * std::sin(k * 0.785f), size / 256, 26);
        c.blit_scaled(icon, cx, cy, size / 256);
    } else {
        c.fill_round_rect(static_cast<int>(cx - w * 0.22f), static_cast<int>(cy - w * 0.17f), static_cast<int>(w * 0.44f),
                          static_cast<int>(w * 0.34f), 10, ps4ui::rgb(0xffffff, 0x30));
        c.fill_rect(static_cast<int>(cx - w * 0.22f) + 8, static_cast<int>(cy - w * 0.17f) + 22, static_cast<int>(w * 0.44f) - 16, 2,
                    ps4ui::rgb(0xffffff, 0x50));
    }
    // the title, centred, on up to three lines (a smaller one when it needs more)
    int px = std::max(12, w / 10), lines = c.wrapped_lines(job.title, px, w - w / 6, ps4ui::Weight::Bold);
    while (lines > 3 && px > 13)
        lines = c.wrapped_lines(job.title, --px, w - w / 6, ps4ui::Weight::Bold);
    std::vector<std::string> rows(1);
    for (size_t i = 0; i <= job.title.size(); i++) {  // (words put on lines as wide as the tile)
        size_t end = job.title.find(' ', i);
        end = end == std::string::npos ? job.title.size() : end;
        const std::string word = job.title.substr(i, end - i);
        if (!rows.back().empty() && c.text_width(rows.back() + " " + word, px, ps4ui::Weight::Bold) > w - w / 6 && rows.size() < 3)
            rows.emplace_back();
        rows.back() += (rows.back().empty() ? "" : " ") + word;
        i = end;
    }
    const int step = px * 5 / 4, top = static_cast<int>(h * 0.79f) - step * (static_cast<int>(rows.size()) - 1) / 2 + px / 3;
    for (size_t k = 0; k < rows.size(); k++) {
        const int tw = std::min(c.text_width(rows[k], px, ps4ui::Weight::Bold), w - w / 6);
        c.text((w - tw) / 2, top + static_cast<int>(k) * step, rows[k], px, ps4ui::rgb(0xffffff, 0xf0), ps4ui::Weight::Bold, w - w / 6);
    }
    std::memcpy(img.pixels.data(), c.data(), img.pixels.size() * 4);
    return true;
}

// The cover cut to a 2:3 tile; one of another shape (a store's banner, a CD case's front) whole, over a darkened,
// enlarged copy of itself
bool cover_tile(const CoverJob &job, Image &img) {
    Picture pic;
    std::string why;
    if (job.cover.empty() || !load_picture(job.cover, pic, why) || pic.width <= 0 || pic.height <= 0)
        return false;
    const int w = img.width, h = img.height;
    const float shape = static_cast<float>(pic.width) / pic.height, tile = static_cast<float>(w) / h;
    shrink_near(pic, w, h);
    cover(pic, w, h, img.pixels.data());
    if (shape < tile * 1.22f && shape > tile * 0.80f)
        return true;
    // (blurred: brought down to a few pixels and up again)
    Picture small;
    small.width = 12, small.height = 18;
    small.pixels.resize(12 * 18);
    Picture whole;
    whole.width = w, whole.height = h;
    whole.pixels = img.pixels;
    shrink_near(whole, 12, 18);
    cover(whole, 12, 18, small.pixels.data());
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const float sx = std::clamp((x + 0.5f) * 12 / w - 0.5f, 0.f, 10.999f), sy = std::clamp((y + 0.5f) * 18 / h - 0.5f, 0.f, 16.999f);
            const int ix = static_cast<int>(sx), iy = static_cast<int>(sy);
            const float fx = smooth(0, 1, sx - ix), fy = smooth(0, 1, sy - iy);
            float part[3];
            for (int k = 0; k < 3; k++) {
                const auto at = [&](int xx, int yy) { return static_cast<float>((small.pixels[static_cast<size_t>(yy) * 12 + xx] >> (8 * k)) & 0xff); };
                part[k] = ((at(ix, iy) * (1 - fx) + at(ix + 1, iy) * fx) * (1 - fy) + (at(ix, iy + 1) * (1 - fx) + at(ix + 1, iy + 1) * fx) * fy) * 0.45f;
            }
            img.pixels[static_cast<size_t>(y) * w + x] = packed(part[0], part[1], part[2]);
        }
    int bw = w, bh = static_cast<int>(w / shape + 0.5f);
    if (bh > h)
        bh = h, bw = static_cast<int>(h * shape + 0.5f);
    std::vector<uint32_t> band(static_cast<size_t>(bw) * bh);
    cover(pic, bw, bh, band.data());
    const int left = (w - bw) / 2, above = bh < h * 2 / 3 ? (h - bh) * 2 / 5 : (h - bh) / 2;
    for (int y = 0; y < bh; y++)
        std::memcpy(&img.pixels[static_cast<size_t>(above + y) * w + left], &band[static_cast<size_t>(y) * bw], static_cast<size_t>(bw) * 4);
    return true;
}

// How far a point is outside a w x h rounded rectangle (less than 0: inside)
float outside(float x, float y, float w, float h, float radius) {
    const float qx = std::fabs(x - w / 2) - w / 2 + radius, qy = std::fabs(y - h / 2) - h / 2 + radius;
    return std::hypot(std::max(qx, 0.f), std::max(qy, 0.f)) + std::min(std::max(qx, qy), 0.f) - radius;
}

// The picture with rounded corners, a hairline of light along its edge and, with a margin, its shadow
Image finished(const Image &img, int margin) {
    const int w = img.width, h = img.height;
    Image out;
    out.width = w + 2 * margin, out.height = h + 2 * margin;
    out.pixels.assign(static_cast<size_t>(out.width) * out.height, 0);
    for (int y = 0; y < out.height; y++)
        for (int x = 0; x < out.width; x++) {
            const float px = x - margin + 0.5f, py = y - margin + 0.5f;
            uint32_t &to = out.pixels[static_cast<size_t>(y) * out.width + x];
            const int ix = x - margin, iy = y - margin;
            const bool in = ix >= 0 && iy >= 0 && ix < w && iy < h;
            if (in && ix >= 14 && iy >= 14 && ix < w - 14 && iy < h - 14) {
                to = img.pixels[static_cast<size_t>(iy) * w + ix] | 0xff000000u;
                continue;
            }
            const float d = outside(px, py, static_cast<float>(w), static_cast<float>(h), CORNER);
            const float covered = in ? std::clamp(0.5f - d, 0.f, 1.f) : 0.f;
            // (the shadow lies 6 px lower than the picture)
            const float far = margin ? std::max(0.f, outside(px, py - 6, static_cast<float>(w), static_cast<float>(h), CORNER) + 4) : 0.f;
            const float shade = margin ? 0.55f * (1 - smooth(0, static_cast<float>(margin) - 2, far)) : 0.f;
            const float light = covered * 26 * (1 - std::clamp(-d - 0.5f, 0.f, 1.f));
            const uint32_t p = in ? img.pixels[static_cast<size_t>(iy) * w + ix] : 0;
            const auto part = [&](int k) { return static_cast<uint32_t>(std::min(255.f * covered, ((p >> k) & 0xff) * covered + light) + 0.5f); };
            const uint32_t alpha = static_cast<uint32_t>((covered + (1 - covered) * shade) * 255 + 0.5f);
            to = part(0) | (part(8) << 8) | (part(16) << 16) | (alpha << 24);
        }
    return out;
}

// The screen behind the grid: the game's background picture along the top, going over into its own colours, blurred
// and dark; without one its cover's (or icon's) colours alone
Image make_backdrop(const CoverJob &job) {
    Image out;
    Picture wide, pic;
    std::string why;
    const bool has_wide = !job.background.empty() && load_picture(job.background, wide, why) && wide.width >= 600 && wide.width > wide.height;
    if (!has_wide && !(!job.cover.empty() && load_picture(job.cover, pic, why) && pic.width > 0)) {
        Image icon = job.icon.empty() ? Image{} : file_icon(job.icon, 256);
        if (icon.empty())
            return out;
        const std::array<float, 3> high = at_brightness(lively_colour(icon), 130), low = at_brightness(lively_colour(icon), 40);
        pic.width = 64, pic.height = 36;
        pic.pixels.resize(64 * 36);
        for (int y = 0; y < 36; y++)
            for (int x = 0; x < 64; x++) {
                const float k = (1 - smooth(0, 1, std::hypot((x - 44) / 42.f, (y - 4) / 30.f)));
                pic.pixels[static_cast<size_t>(y) * 64 + x] = packed(low[0] + (high[0] - low[0]) * k, low[1] + (high[1] - low[1]) * k, low[2] + (high[2] - low[2]) * k);
            }
    }
    // its colours: 64x36 pixels of it, blurred
    constexpr int AW = 64, AH = 36;
    Picture near = has_wide ? wide : pic;
    shrink_near(near, AW, AH);
    std::vector<uint32_t> tiny(AW * AH);
    cover(near, AW, AH, tiny.data());
    std::array<std::vector<float>, 3> tone;
    for (int k = 0; k < 3; k++) {
        std::vector<float> &t = tone[k];
        t.resize(AW * AH);
        for (int i = 0; i < AW * AH; i++)
            t[i] = static_cast<float>((tiny[i] >> (8 * k)) & 0xff);
        std::vector<float> was;
        for (int pass = 0; pass < 3; pass++)
            for (const bool across : {true, false}) {
                was = t;
                for (int y = 0; y < AH; y++)
                    for (int x = 0; x < AW; x++) {
                        float sum = 0;
                        for (int d = -4; d <= 4; d++)
                            sum += across ? was[y * AW + std::clamp(x + d, 0, AW - 1)] : was[std::clamp(y + d, 0, AH - 1) * AW + x];
                        t[y * AW + x] = sum / 9;
                    }
            }
    }
    out.width = BACK_W, out.height = BACK_H;
    out.pixels.resize(static_cast<size_t>(BACK_W) * BACK_H);
    const int wide_h = has_wide ? std::clamp(static_cast<int>(static_cast<long long>(BACK_W) * wide.height / wide.width), 400, 760) : 0;
    std::vector<uint32_t> art(static_cast<size_t>(BACK_W) * wide_h);
    if (has_wide) {
        shrink_near(wide, BACK_W, wide_h);
        cover(wide, BACK_W, wide_h, art.data());
    }
    std::vector<float> across(BACK_W), column(BACK_W);
    std::vector<int> from(BACK_W);
    for (int x = 0; x < BACK_W; x++) {
        const float sx = std::clamp((x + 0.5f) * AW / BACK_W - 0.5f, 0.f, AW - 1.001f);
        from[x] = static_cast<int>(sx);
        across[x] = sx - from[x];
        column[x] = 0.30f + 0.62f * smooth(120, 1250, static_cast<float>(x));  // (the title is at the left: darker there)
    }
    static const float bayer[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
    std::vector<float> line(BACK_W);
    for (int y = 0; y < BACK_H; y++) {
        const float sy = std::clamp((y + 0.5f) * AH / BACK_H - 0.5f, 0.f, AH - 1.001f), fy = sy - static_cast<int>(sy);
        const float down = smooth(330, 1000, static_cast<float>(y)) * 0.90f;
        const float above = 0.55f + 0.45f * smooth(20, 170, static_cast<float>(y));  // (the top row's words)
        const float shown = has_wide ? 1 - smooth(wide_h * 0.42f, wide_h * 0.97f, static_cast<float>(y)) : 0.f;
        uint32_t *const to = &out.pixels[static_cast<size_t>(y) * BACK_W];
        std::fill(to, to + BACK_W, 0xff000000u);
        const uint32_t *const picture = shown > 0 ? &art[static_cast<size_t>(y) * BACK_W] : nullptr;
        for (int k = 0; k < 3; k++) {
            const float *const a = &tone[k][static_cast<size_t>(static_cast<int>(sy)) * AW], *const b = a + AW;
            for (int x = 0; x < BACK_W; x++) {
                const int i = from[x];
                const float fx = across[x];
                line[x] = ((a[i] * (1 - fx) + a[i + 1] * fx) * (1 - fy) + (b[i] * (1 - fx) + b[i + 1] * fx) * fy) * 0.40f;
            }
            if (picture)
                for (int x = 0; x < BACK_W; x++)
                    line[x] += (static_cast<float>((picture[x] >> (8 * k)) & 0xff) * column[x] * above - line[x]) * shown;
            for (int x = 0; x < BACK_W; x++) {
                // (dithered: a TV shows the steps of a dark gradient)
                const float v = line[x] + (BOTTOM[k] - line[x]) * down + bayer[y & 3][x & 3] * 0.0625f;
                to[x] |= static_cast<uint32_t>(std::min(v, 255.f)) << (8 * k);
            }
        }
    }
    return out;
}

Image make_picture(const CoverJob &job) {
    if (job.kind == CoverJob::Backdrop)
        return make_backdrop(job);
    Image img;
    img.width = job.width, img.height = job.height;
    img.pixels.assign(static_cast<size_t>(job.width) * job.height, 0xff000000u);
    if (!cover_tile(job, img) && (job.kind == CoverJob::Cover || !icon_tile(job, img)))
        return Image{};
    return finished(img, job.kind == CoverJob::Tile ? LIBRARY_SHADOW : 0);
}

void *cover_thread(void *) {
    ps4ui::set_serial(true);  // (the canvas's threads are the desktop's)
#ifndef WINEPS4_HOST_TEST
    ps4_kit_set_thread_priority(710);  // (below a program's threads: port/include/ps4_prio.h)
#endif
    for (;;) {
        CoverJob job;
        {
            std::unique_lock lock(covers_lock);
            covers_wake.wait(lock, [] { return !covers_wanted.empty(); });
            // the tiles first, the last backdrop asked for after them
            auto at = std::find_if(covers_wanted.begin(), covers_wanted.end(), [](const CoverJob &j) { return j.kind != CoverJob::Backdrop; });
            if (at == covers_wanted.end())
                at = std::prev(covers_wanted.end());
            job = std::move(*at);
            covers_wanted.erase(at);
        }
        auto done = std::make_shared<const Image>(make_picture(job));
        std::lock_guard lock(covers_lock);
        if (covers_asked.count(job.key)) {  // (not dropped meanwhile)
            covers_done[job.key] = CoverDone{std::move(done), covers_look};
            covers_new = true;
        }
    }
    return nullptr;
}

// Everything a picture of the item is made from, then which picture
std::string picture_prefix(const LibraryItem &item) {
    return item.key + "|" + item.cover + "|" + std::to_string(item.cover_time) + "|" + item.background + "|" +
           std::to_string(item.background_time) + "|" + item.title + "|";
}

// The picture when it's made; else it's asked for, once
std::shared_ptr<const Image> picture_of(const LibraryItem &item, CoverJob::Kind kind, int width, int height, IconOf icon_of) {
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
    const std::string key = picture_prefix(item) + "ctb"[kind] + std::to_string(width) + "x" + std::to_string(height);
    std::lock_guard lock(covers_lock);
    const auto it = covers_done.find(key);
    if (it != covers_done.end()) {
        it->second.used = covers_look;
        return it->second.image;
    }
    if (covers_asked.insert(key).second) {
        CoverJob job{kind, key, item.cover, item.background, icon_of ? icon_of(item) : std::string(), item.title, width, height};
        if (kind == CoverJob::Backdrop)  // (one wanted at a time: the chosen item's)
            for (auto j = covers_wanted.begin(); j != covers_wanted.end();)
                j = j->kind == CoverJob::Backdrop ? (covers_asked.erase(j->key), covers_wanted.erase(j)) : std::next(j);
        covers_wanted.push_back(std::move(job));
        covers_wake.notify_one();
    }
    return nullptr;
}

// The ones not looked at for longest go, when there are more than so many of a kind
void drop_oldest(bool backdrops, size_t most) {
    for (;;) {
        size_t n = 0;
        auto oldest = covers_done.end();
        for (auto it = covers_done.begin(); it != covers_done.end(); ++it) {
            if ((it->first[it->first.rfind('|') + 1] == 'b') != backdrops)
                continue;
            n++;
            if (oldest == covers_done.end() || it->second.used < oldest->second.used)
                oldest = it;
        }
        if (n <= most || oldest->second.used + 1 >= covers_look)  // (never one the last picture showed)
            return;
        covers_asked.erase(oldest->first);
        covers_done.erase(oldest);
    }
}

} // namespace

const ps4ui::Image *library_cover(const LibraryItem &item, int width, int height) {
    if (item.cover.empty())
        return nullptr;
    const std::shared_ptr<const Image> p = picture_of(item, CoverJob::Cover, width, height, nullptr);
    return p && !p->empty() ? p.get() : nullptr;
}

const ps4ui::Image *library_tile(const LibraryItem &item, int width, int height, IconOf icon_of) {
    const std::shared_ptr<const Image> p = picture_of(item, CoverJob::Tile, width, height, icon_of);
    return p && !p->empty() ? p.get() : nullptr;
}

std::shared_ptr<const ps4ui::Image> library_backdrop(const LibraryItem &item, IconOf icon_of) {
    return picture_of(item, CoverJob::Backdrop, 0, 0, icon_of);
}

bool library_covers_changed() {
    if (!covers_new.exchange(false))
        return false;
    std::lock_guard lock(covers_lock);
    covers_look++;
    drop_oldest(false, COVERS_KEPT);
    drop_oldest(true, BACKDROPS_KEPT);
    return true;
}

void library_covers_trim(const std::vector<LibraryItem> &keep) {
    std::set<std::string> prefixes;
    for (const LibraryItem &it : keep)
        prefixes.insert(picture_prefix(it));
    const auto kept = [&](const std::string &key) { return prefixes.count(key.substr(0, key.rfind('|') + 1)) > 0; };
    std::lock_guard lock(covers_lock);
    for (auto it = covers_wanted.begin(); it != covers_wanted.end();)
        it = kept(it->key) ? std::next(it) : covers_wanted.erase(it);
    for (auto it = covers_done.begin(); it != covers_done.end();)
        it = kept(it->first) ? std::next(it) : covers_done.erase(it);
    for (auto it = covers_asked.begin(); it != covers_asked.end();)
        it = kept(*it) ? std::next(it) : covers_asked.erase(it);
}

} // namespace shell
