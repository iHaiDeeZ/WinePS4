// The Library's "Start without Steam" (nosteam.h): Steam's files read, gbe_fork's folder made
#include "nosteam.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include "shell.h"

namespace shell {

namespace {

const char *const C_DRIVE = "/data/WinePS4/prefix/drive_c";
const char *const GBE_DIR = "/app0/wine/gbe";  // (app/package.sh: deps/gbe-out from scripts/build-gbe.ps1)
const unsigned long long STEAM_ID_BASE = 76561197960265728ull;  // (an individual account's Steam ID less its account ID)

std::string lower(std::string s) {
    for (char &c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool ends_with(const std::string &s, const char *suffix) {
    const size_t n = std::strlen(suffix);
    return s.size() >= n && lower(s.substr(s.size() - n)) == suffix;
}

bool is_file(const std::string &path) {
    struct stat st{};
    return stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

bool is_dir(const std::string &path) {
    struct stat st{};
    return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

long long file_size(const std::string &path) {
    struct stat st{};
    return stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) ? static_cast<long long>(st.st_size) : -1;
}

void make_dirs(const std::string &path) {
    for (size_t at = 1; at <= path.size(); at++)
        if (at == path.size() || path[at] == '/')
            mkdir(path.substr(0, at).c_str(), 0777);
}

std::string base_name(const std::string &path) {
    const size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

// A console path under the C: drive as Windows' (C:\...); "" for one elsewhere
std::string windows_c_path(const std::string &path) {
    const std::string c = C_DRIVE;
    if (path.rfind(c, 0) != 0 || (path.size() > c.size() && path[c.size()] != '/'))
        return {};
    std::string w = "C:" + path.substr(c.size());
    std::replace(w.begin(), w.end(), '/', '\\');
    return w.size() == 2 ? w + "\\" : w;
}

bool write_text(const std::string &path, const std::string &text) {
    const std::string temp = path + ".new";
    FILE *f = std::fopen(temp.c_str(), "wb");
    if (!f)
        return false;
    const bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size() && std::fflush(f) == 0;
    std::fclose(f);
    if (!ok || std::rename(temp.c_str(), path.c_str()) != 0) {
        unlink(temp.c_str());
        return false;
    }
    return true;
}

bool read_all(const std::string &path, std::vector<unsigned char> &data) {
    FILE *f = std::fopen(path.c_str(), "rb");
    if (!f)
        return false;
    data.clear();
    unsigned char buffer[65536];
    size_t n;
    while ((n = std::fread(buffer, 1, sizeof buffer, f)) > 0)
        data.insert(data.end(), buffer, buffer + n);
    std::fclose(f);
    return true;
}

// from's copy at to, unless one the same is there already
bool copy_if_changed(const std::string &from, const std::string &to) {
    std::vector<unsigned char> a, b;
    if (!read_all(from, a))
        return false;
    if (file_size(to) == static_cast<long long>(a.size()) && read_all(to, b) && a == b)
        return true;
    const std::string temp = to + ".new";
    FILE *f = std::fopen(temp.c_str(), "wb");
    if (!f)
        return false;
    const bool ok = std::fwrite(a.data(), 1, a.size(), f) == a.size() && std::fflush(f) == 0;
    std::fclose(f);
    if (!ok || std::rename(temp.c_str(), to.c_str()) != 0) {
        unlink(temp.c_str());
        return false;
    }
    return true;
}

// --- text VDF (app manifests, loginusers.vdf): every value with its keys' path, lower case, '/' between

std::vector<std::pair<std::string, std::string>> read_vdf(const std::string &path) {
    std::vector<std::pair<std::string, std::string>> out;
    std::vector<unsigned char> data;
    if (!read_all(path, data))
        return out;
    std::vector<std::string> keys;
    std::string pending;  // a key whose value hasn't come yet
    bool have_pending = false;
    for (size_t i = 0; i < data.size(); i++) {
        const char c = static_cast<char>(data[i]);
        if (c == '"') {
            std::string s;
            for (i++; i < data.size() && data[i] != '"'; i++) {
                if (data[i] == '\\' && i + 1 < data.size())
                    i++;
                s += static_cast<char>(data[i]);
            }
            if (!have_pending) {
                pending = s, have_pending = true;
            } else {
                std::string full;
                for (const std::string &k : keys)
                    full += k + "/";
                out.emplace_back(lower(full + pending), s);
                have_pending = false;
            }
        } else if (c == '{') {
            keys.push_back(have_pending ? lower(pending) : std::string());
            have_pending = false;
        } else if (c == '}') {
            if (!keys.empty())
                keys.pop_back();
            have_pending = false;
        }
    }
    return out;
}

// --- appinfo.vdf (binary): an app's keys and values, paths as above

struct Reader {
    const unsigned char *p, *end;
    bool ok = true;
    template <typename T> T get() {
        T v{};
        if (end - p < static_cast<long>(sizeof v)) {
            ok = false;
            return v;
        }
        std::memcpy(&v, p, sizeof v);
        p += sizeof v;
        return v;
    }
    std::string cstr() {
        const unsigned char *z = static_cast<const unsigned char *>(std::memchr(p, 0, static_cast<size_t>(end - p)));
        if (!z) {
            ok = false;
            return {};
        }
        std::string s(reinterpret_cast<const char *>(p), static_cast<size_t>(z - p));
        p = z + 1;
        return s;
    }
};

// One level of binary key-values, into out (recursing into sub-trees) until its end mark
bool read_binary_kv(Reader &r, const std::vector<std::string> &strings, const std::string &path,
                    std::vector<std::pair<std::string, std::string>> &out, int depth = 0) {
    if (depth > 32)
        return false;
    while (r.ok && r.p < r.end) {
        const uint8_t type = r.get<uint8_t>();
        if (type == 0x08 || type == 0x0b)
            return true;
        std::string key;
        if (!strings.empty()) {
            const uint32_t index = r.get<uint32_t>();
            if (index >= strings.size())
                return false;
            key = strings[index];
        } else {
            key = r.cstr();
        }
        const std::string full = path + lower(key);
        char number[32];
        switch (type) {
        case 0x00:
            if (!read_binary_kv(r, strings, full + "/", out, depth + 1))
                return false;
            break;
        case 0x01:
            out.emplace_back(full, r.cstr());
            break;
        case 0x02: case 0x04: case 0x06:
            std::snprintf(number, sizeof number, "%d", r.get<int32_t>());
            out.emplace_back(full, number);
            break;
        case 0x03:
            std::snprintf(number, sizeof number, "%g", static_cast<double>(r.get<float>()));
            out.emplace_back(full, number);
            break;
        case 0x07: case 0x0a:
            std::snprintf(number, sizeof number, "%llu", static_cast<unsigned long long>(r.get<uint64_t>()));
            out.emplace_back(full, number);
            break;
        default:
            return false;  // (a type this doesn't know: the rest can't be read)
        }
    }
    return r.ok;
}

// appid's entry in Steam's appcache/appinfo.vdf (versions 27-29: 29 keeps the keys' names in a table at
// the end). Read an entry header at a time, skipping the others: the file holds every app Steam has seen.
std::vector<std::pair<std::string, std::string>> appinfo(const std::string &file, uint32_t appid) {
    std::vector<std::pair<std::string, std::string>> out;
    FILE *f = std::fopen(file.c_str(), "rb");
    if (!f)
        return out;
    uint32_t head[2];
    std::vector<std::string> strings;
    int version = 0;
    if (std::fread(head, 4, 2, f) == 2 && (head[0] & 0xffffff00u) == 0x07564400u)
        version = static_cast<int>(head[0] & 0xff);
    if (version >= 0x29) {
        int64_t table = 0;
        if (std::fread(&table, 8, 1, f) == 1) {
            const long here = std::ftell(f);
            std::fseek(f, 0, SEEK_END);
            const long size = std::ftell(f);
            if (table > here && table < size) {
                std::vector<unsigned char> data(static_cast<size_t>(size - table));
                std::fseek(f, static_cast<long>(table), SEEK_SET);
                if (std::fread(data.data(), 1, data.size(), f) == data.size()) {
                    Reader r{data.data(), data.data() + data.size()};
                    const uint32_t count = r.get<uint32_t>();
                    for (uint32_t i = 0; i < count && r.ok; i++)
                        strings.push_back(r.cstr());
                }
            }
            std::fseek(f, here, SEEK_SET);
        }
        if (strings.empty())
            version = 0;
    }
    if (version < 0x27 || version > 0x29) {
        std::fclose(f);
        return out;
    }
    for (;;) {
        uint32_t entry[2];  // appid, size (the rest of the entry)
        if (std::fread(entry, 4, 2, f) != 2 || entry[0] == 0)
            break;
        if (entry[0] != appid) {
            if (std::fseek(f, static_cast<long>(entry[1]), SEEK_CUR) != 0)
                break;
            continue;
        }
        std::vector<unsigned char> data(entry[1]);
        if (std::fread(data.data(), 1, data.size(), f) != data.size())
            break;
        // (info state, last updated, PICS token, SHA-1, change number; from 28 the binary data's SHA-1)
        const size_t skip = version >= 0x28 ? 60 : 40;
        if (data.size() > skip) {
            Reader r{data.data() + skip, data.data() + data.size()};
            read_binary_kv(r, strings, "", out);
        }
        break;
    }
    std::fclose(f);
    return out;
}

std::string value_of(const std::vector<std::pair<std::string, std::string>> &kv, const std::string &path) {
    for (const auto &[k, v] : kv)
        if (k == path)
            return v;
    return {};
}

// A path Steam gives inside the game's folder (backslashes) as the console's
std::string in_folder(NoSteamResolver resolve, const std::string &folder, std::string rel) {
    std::replace(rel.begin(), rel.end(), '\\', '/');
    while (!rel.empty() && (rel[0] == '/' || rel.rfind("./", 0) == 0))
        rel.erase(0, rel[0] == '/' ? 1 : 2);
    if (rel.empty())
        return folder;
    const std::string full = folder + "/" + rel;
    const std::string w = windows_c_path(full);
    return w.empty() ? full : resolve(w);
}

// Programs in a game's folder that aren't its tools (installers, crash reporters, redistributables)
bool tool_program(const std::string &name) {
    const std::string l = lower(name);
    for (const char *part : {"setup", "unins", "redist", "crash", "report", "dxsetup", "dotnet", "vcredist", "prereq", "install",
                             "updater", "cleanup", "touchup", "easyanticheat", "be_service", "battleye"})
        if (l.find(part) != std::string::npos)
            return true;
    return false;
}

void find_programs(const std::string &dir, int depth, std::vector<std::pair<long long, std::string>> &found) {
    DIR *d = opendir(dir.c_str());
    if (!d)
        return;
    std::vector<std::string> subdirs;
    while (dirent *e = readdir(d)) {
        const std::string name = e->d_name;
        if (name == "." || name == "..")
            continue;
        const std::string path = dir + "/" + name;
        if (ends_with(name, ".exe") && !tool_program(name)) {
            const long long size = file_size(path);
            if (size > 0)
                found.emplace_back(size, path);
        } else if ((depth > 0 || lower(name) == "binaries" || lower(name) == "win64" || lower(name) == "win32") && is_dir(path) && lower(name) != "_commonredist" && lower(name) != "redist" &&
                   lower(name) != "directx" && lower(name) != "support") {
            subdirs.push_back(path);
        }
    }
    closedir(d);
    for (const std::string &s : subdirs)
        find_programs(s, depth > 0 ? depth - 1 : 0, found);
}

std::string steam_root(NoSteamResolver resolve) { return resolve("C:\\Program Files (x86)\\Steam"); }

// The PE file's sections' names
std::vector<std::string> pe_sections(const std::string &exe) {
    std::vector<std::string> names;
    FILE *f = std::fopen(exe.c_str(), "rb");
    if (!f)
        return names;
    unsigned char dos[64];
    uint32_t pe = 0;
    if (std::fread(dos, 1, sizeof dos, f) == sizeof dos && dos[0] == 'M' && dos[1] == 'Z') {
        std::memcpy(&pe, dos + 0x3c, 4);
        unsigned char header[24];
        if (std::fseek(f, static_cast<long>(pe), SEEK_SET) == 0 && std::fread(header, 1, sizeof header, f) == sizeof header &&
            std::memcmp(header, "PE\0\0", 4) == 0) {
            uint16_t count = 0, optional = 0;
            std::memcpy(&count, header + 6, 2);
            std::memcpy(&optional, header + 20, 2);
            if (std::fseek(f, static_cast<long>(pe + 24 + optional), SEEK_SET) == 0)
                for (uint16_t i = 0; i < count && i < 96; i++) {
                    unsigned char section[40];
                    if (std::fread(section, 1, sizeof section, f) != sizeof section)
                        break;
                    names.emplace_back(reinterpret_cast<const char *>(section), strnlen(reinterpret_cast<const char *>(section), 8));
                }
        }
    }
    std::fclose(f);
    return names;
}

std::string ini_line(const std::string &key, const std::string &value) {
    std::string v = value;
    std::replace(v.begin(), v.end(), '\n', ' ');
    std::replace(v.begin(), v.end(), '\r', ' ');
    return key + "=" + v + "\n";
}

} // namespace

std::string nosteam_folder(const std::string &appid) {
    return std::string(C_DRIVE) + "/ProgramData/WinePS4/nosteam/" + appid;
}

bool nosteam_available() {
    return is_file(std::string(GBE_DIR) + "/x32/steam_api.dll") && is_file(std::string(GBE_DIR) + "/x64/steam_api64.dll");
}

bool exe_needs_steam_client(const std::string &exe) {
    for (const std::string &s : pe_sections(exe))
        if (s == ".bind")
            return true;
    return false;
}

std::vector<SteamProgram> steam_programs(NoSteamResolver resolve, const std::string &appid, const std::string &folder) {
    std::vector<SteamProgram> list;
    const auto known = [&](const std::string &exe) {
        return std::any_of(list.begin(), list.end(), [&](const SteamProgram &p) { return lower(p.exe) == lower(exe); });
    };
    // Steam's launch options for Windows, the default first, none for a beta branch
    const auto kv = appinfo(steam_root(resolve) + "/appcache/appinfo.vdf", static_cast<uint32_t>(std::strtoul(appid.c_str(), nullptr, 10)));
    std::map<std::string, std::map<std::string, std::string>> options;  // option number -> its keys
    const std::string prefix = "appinfo/config/launch/";
    for (const auto &[k, v] : kv)
        if (k.rfind(prefix, 0) == 0) {
            const size_t slash = k.find('/', prefix.size());
            if (slash != std::string::npos)
                options[k.substr(prefix.size(), slash - prefix.size())][k.substr(slash + 1)] = v;
        }
    std::vector<std::pair<int, SteamProgram>> ranked;
    for (auto &[n, o] : options) {
        const std::string os = lower(o["config/oslist"]), exe = o["executable"], type = lower(o["type"]);
        if (exe.empty() || !o["config/betakey"].empty() || (!os.empty() && os.find("windows") == std::string::npos) ||
            !ends_with(exe, ".exe") || type == "server" || type == "editor" || type == "vr")
            continue;
        SteamProgram p;
        p.exe = in_folder(resolve, folder, exe);
        p.args = o["arguments"];
        p.workdir = o["workingdir"].empty() ? std::string() : in_folder(resolve, folder, o["workingdir"]);
        p.label = o["description"].empty() ? "Steam's launch option" : "Steam's launch option: " + o["description"];
        if (!is_file(p.exe))
            continue;
        const int rank = (type == "default" || type.empty() || type == "none") ? 0 : 1;
        ranked.emplace_back(rank * 1000 + std::atoi(n.c_str()), p);
    }
    std::stable_sort(ranked.begin(), ranked.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
    for (const auto &[rank, p] : ranked)
        if (!(known(p.exe) && p.args.empty()))
            list.push_back(p);
    // then the folder's programs, the largest first (two folders deep, and an Unreal Engine game's
    // <Project>/Binaries/Win64 below them: v01.53)
    std::vector<std::pair<long long, std::string>> found;
    find_programs(folder, 2, found);
    std::sort(found.begin(), found.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
    for (const auto &[size, exe] : found)
        if (!known(exe) && list.size() < 12)
            list.push_back(SteamProgram{exe, "", "", "in its folder"});
    return list;
}

NoSteamStart nosteam_prepare(NoSteamResolver resolve, const std::string &appid, const std::string &folder,
                             const std::string &manifest, const std::string &exe) {
    NoSteamStart s;
    if (!nosteam_available()) {
        s.error = "This WinePS4 package has no gbe_fork (/app0/wine/gbe): it was built without scripts/build-gbe.ps1.";
        return s;
    }
    // the program: the one chosen on its settings page, else Steam's own launch option
    SteamProgram program;
    if (!exe.empty() && is_file(exe)) {
        program.exe = exe;
        for (const SteamProgram &p : steam_programs(resolve, appid, folder))
            if (p.exe == exe) {
                program = p;
                break;
            }
    } else {
        const std::vector<SteamProgram> list = steam_programs(resolve, appid, folder);
        if (!list.empty())
            program = list[0];
    }
    if (program.exe.empty()) {
        s.error = "No program to start was found in its folder.";
        return s;
    }
    s.program = program.exe;
    if (exe_needs_steam_client(program.exe)) {
        s.error = base_name(program.exe) + " is wrapped by Steam's own DRM, which asks the Steam client for itself: "
                  "start this game with Steam.";
        return s;
    }
    // the account: the last one signed in on this console's Steam
    const std::string steam = steam_root(resolve);
    std::string steamid, name;
    {
        std::map<std::string, std::map<std::string, std::string>> users;
        for (const auto &[k, v] : read_vdf(steam + "/config/loginusers.vdf"))
            if (k.rfind("users/", 0) == 0) {
                const size_t slash = k.find('/', 6);
                if (slash != std::string::npos)
                    users[k.substr(6, slash - 6)][k.substr(slash + 1)] = v;
            }
        for (auto &[id, u] : users)
            if (steamid.empty() || u["mostrecent"] == "1") {
                steamid = id;
                name = !u["personaname"].empty() ? u["personaname"] : u["accountname"];
            }
    }
    if (name.empty())
        name = "Player";
    s.account = name;
    // from the game's app manifest: its language, its DLC installed through Steam
    std::string language = "english";
    std::vector<std::string> dlcs;
    for (const auto &[k, v] : read_vdf(manifest)) {
        if (k == "appstate/userconfig/language" && !v.empty())
            language = lower(v);
        else if (k.rfind("appstate/installeddepots/", 0) == 0 && ends_with(k, "/dlcappid") && !v.empty() &&
                 std::find(dlcs.begin(), dlcs.end(), v) == dlcs.end())
            dlcs.push_back(v);
    }
    // gbe_fork's folder: its DLLs (from the package, again when they changed) and steam_settings
    const std::string dir = nosteam_folder(appid), settings = dir + "/steam_settings";
    make_dirs(settings);
    if (!copy_if_changed(std::string(GBE_DIR) + "/x32/steam_api.dll", dir + "/steam_api.dll") ||
        !copy_if_changed(std::string(GBE_DIR) + "/x64/steam_api64.dll", dir + "/steam_api64.dll")) {
        s.error = "gbe_fork's steam_api could not be copied to " + windows_c_path(dir) + ".";
        return s;
    }
    std::string user = "# WinePS4's Library writes this before each start without Steam (Steam's own account)\n[user::general]\n";
    user += ini_line("account_name", name);
    if (!steamid.empty())
        user += ini_line("account_steamid", steamid);
    user += ini_line("language", language);
    std::string app = "# WinePS4's Library writes this before each start without Steam\n"
                      "# DLC: only the ones installed through Steam (the app manifest's depots)\n[app::dlcs]\nunlock_all=0\n";
    for (const std::string &d : dlcs)
        app += ini_line(d, "DLC " + d);
    // (where the game is: gbe_fork answers GetAppInstallDir with a path relative to its DLL's folder)
    const std::string game_w = windows_c_path(folder);
    if (!game_w.empty())
        app += "[app::paths]\n" + ini_line(appid, "..\\..\\..\\..\\" + game_w.substr(3));
    if (!write_text(settings + "/steam_appid.txt", appid + "\n") || !write_text(settings + "/configs.user.ini", user) ||
        !write_text(settings + "/configs.app.ini", app)) {
        s.error = "gbe_fork's settings could not be written in " + windows_c_path(settings) + ".";
        return s;
    }
    // what the game's process gets
    s.args.push_back(program.exe);
    if (!program.args.empty()) {
        // (a command line's words; quotes taken out as Windows' would)
        std::string word;
        bool quoted = false, any = false;
        for (const char ch : program.args + " ") {
            if (ch == '"') {
                quoted = !quoted, any = true;
            } else if ((ch == ' ' || ch == '\t') && !quoted) {
                if (any || !word.empty())
                    s.args.push_back(word);
                word.clear(), any = false;
            } else {
                word += ch;
            }
        }
    }
    s.env.push_back("WINEPS4_STEAM_API_DIR=" + windows_c_path(dir));
    s.env.push_back("SteamAppId=" + appid);
    s.env.push_back("SteamGameId=" + appid);
    if (!program.workdir.empty() && is_dir(program.workdir))
        s.env.push_back("WINEPS4_WORKDIR=" + program.workdir);
    // Steam Cloud's files where Steam keeps them (Steam\userdata\<account ID>\<appid>\remote), so the
    // game finds the same saves both ways; without Steam's account folder, gbe_fork's own (AppData\Roaming\GSE Saves)
    const unsigned long long id64 = std::strtoull(steamid.c_str(), nullptr, 10);
    const std::string userdata = steam + "/userdata/" + std::to_string(id64 > STEAM_ID_BASE ? id64 - STEAM_ID_BASE : 0);
    if (id64 > STEAM_ID_BASE && is_dir(userdata) && !windows_c_path(userdata).empty()) {
        s.saves = windows_c_path(userdata) + "\\" + appid + "\\remote";
        s.env.push_back("GseSavePath=" + windows_c_path(userdata) + "\\");
    } else {
        s.saves = "C:\\users\\ps4\\AppData\\Roaming\\GSE Saves\\" + appid + "\\remote";
    }
    std::string line = "desktop: start without Steam: appid " + appid + ", " + program.exe +
                       (program.args.empty() ? "" : " " + program.args) + ", as " + name + " (" + language + ", " +
                       std::to_string(dlcs.size()) + " DLC), Steam Cloud files in " + s.saves + "\n";
    ps4_log_line(line.c_str());
    return s;
}

} // namespace shell
