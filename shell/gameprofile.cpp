// WinePS4's per-game settings (gameprofile.h): reading and writing a program's profile
#include "gameprofile.h"

#include <cctype>
#include <cstdio>
#include <cstring>

#include <sys/stat.h>
#include <unistd.h>

namespace shell {

const char *const PROFILES_DIR = "/data/WinePS4/profiles";

namespace {

std::string trim(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n'))
        s.pop_back();
    size_t at = 0;
    while (at < s.size() && (s[at] == ' ' || s[at] == '\t'))
        at++;
    return s.substr(at);
}

std::string lower(std::string s) {
    for (char &c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// a dxvk.conf line's key (before '='), as written
std::string dxvk_key(const std::string &line) {
    const size_t eq = line.find('=');
    return trim(eq == std::string::npos ? line : line.substr(0, eq));
}

} // namespace

bool GameProfile::has_env(const std::string &key) const {
    for (const auto &[k, v] : env)
        if (k == key)
            return true;
    return false;
}

std::string GameProfile::env_value(const std::string &key) const {
    for (const auto &[k, v] : env)
        if (k == key)
            return v;
    return {};
}

void GameProfile::set_env(const std::string &key, const std::string &value) {
    for (auto &[k, v] : env)
        if (k == key) {
            v = value;
            return;
        }
    env.emplace_back(key, value);
}

void GameProfile::remove_env(const std::string &key) {
    for (auto it = env.begin(); it != env.end();)
        it = it->first == key ? env.erase(it) : it + 1;
}

std::string GameProfile::dxvk_value(const std::string &key) const {
    for (const std::string &line : dxvk)
        if (lower(dxvk_key(line)) == lower(key)) {
            const size_t eq = line.find('=');
            return eq == std::string::npos ? std::string() : trim(line.substr(eq + 1));
        }
    return {};
}

void GameProfile::set_dxvk(const std::string &key, const std::string &value) {
    for (auto it = dxvk.begin(); it != dxvk.end();) {
        if (lower(dxvk_key(*it)) == lower(key)) {
            if (value.empty()) {
                it = dxvk.erase(it);
                continue;
            }
            *it = key + " = " + value;
            return;
        }
        ++it;
    }
    if (!value.empty())
        dxvk.push_back(key + " = " + value);
}

std::string dll_override_name(std::string name) {
    name = lower(trim(name));
    if (name.size() > 4 && name.compare(name.size() - 4, 4, ".dll") == 0)
        name.resize(name.size() - 4);
    return name;
}

std::string GameProfile::dll_mode(const std::string &name) const {
    for (const auto &[k, v] : dlls)
        if (k == dll_override_name(name))
            return v;
    return {};
}

bool GameProfile::has_dll(const std::string &name) const {
    for (const auto &[k, v] : dlls)
        if (k == dll_override_name(name))
            return true;
    return false;
}

void GameProfile::set_dll(const std::string &name, const std::string &mode) {
    const std::string key = dll_override_name(name);
    for (auto it = dlls.begin(); it != dlls.end(); ++it)
        if (it->first == key) {
            if (mode.empty())
                dlls.erase(it);
            else
                it->second = mode;
            return;
        }
    if (!mode.empty())
        dlls.emplace_back(key, mode);
}

std::string profile_name(const std::string &program) {
    const size_t slash = program.find_last_of("/\\");
    return lower(slash == std::string::npos ? program : program.substr(slash + 1));
}

std::string profile_file(const std::string &program) {
    return std::string(PROFILES_DIR) + "/" + profile_name(program) + ".ini";
}

GameProfile profile_load(const std::string &program) {
    GameProfile p;
    p.name = profile_name(program);
    FILE *f = std::fopen(profile_file(program).c_str(), "r");
    if (!f)
        return p;
    char buffer[2048];
    int section = 0;  // 1 [env], 2 [dxvk], 3 [dlls], 4 [args]
    while (std::fgets(buffer, sizeof buffer, f)) {
        const std::string line = trim(buffer);
        if (line.empty())
            continue;
        if (line[0] == '#' || line[0] == ';') {
            if (p.empty())
                p.comments.push_back(line);
            continue;
        }
        if (line[0] == '[') {
            const std::string s = lower(line);
            section = s.rfind("[env]", 0) == 0 ? 1 : s.rfind("[dxvk]", 0) == 0 ? 2 : s.rfind("[dlls]", 0) == 0 ? 3 :
                      s.rfind("[args]", 0) == 0 ? 4 : 0;
            continue;
        }
        if (section == 4) {
            p.args.push_back(line);
        } else if (section == 3) {
            const size_t eq = line.find('=');
            if (eq != std::string::npos && eq > 0 && !dll_override_name(line.substr(0, eq)).empty())
                p.set_dll(line.substr(0, eq), lower(trim(line.substr(eq + 1))));
        } else if (section == 2) {
            p.dxvk.push_back(line);
        } else if (section == 1) {
            const size_t eq = line.find('=');
            if (eq != std::string::npos && eq > 0)
                p.env.emplace_back(trim(line.substr(0, eq)), line.substr(eq + 1));
        }
    }
    std::fclose(f);
    return p;
}

bool profile_save(const GameProfile &p) {
    const std::string file = profile_file(p.name);
    if (p.empty()) {
        unlink(file.c_str());
        return true;
    }
    mkdir(PROFILES_DIR, 0777);
    const std::string temp = file + ".new";
    FILE *f = std::fopen(temp.c_str(), "w");
    if (!f)
        return false;
    if (p.comments.empty())
        std::fprintf(f, "# WinePS4's settings for %s (the Library's game settings; read as it starts)\n", p.name.c_str());
    for (const std::string &c : p.comments)
        std::fprintf(f, "%s\n", c.c_str());
    if (!p.env.empty()) {
        std::fprintf(f, "[env]\n");
        for (const auto &[k, v] : p.env)
            std::fprintf(f, "%s=%s\n", k.c_str(), v.c_str());
    }
    if (!p.dxvk.empty()) {
        std::fprintf(f, "[dxvk]\n");
        for (const std::string &line : p.dxvk)
            std::fprintf(f, "%s\n", line.c_str());
    }
    if (!p.args.empty()) {
        std::fprintf(f, "[args]\n");
        for (const std::string &line : p.args)
            std::fprintf(f, "%s\n", line.c_str());
    }
    if (!p.dlls.empty()) {
        std::fprintf(f, "[dlls]\n");
        for (const auto &[k, v] : p.dlls)
            std::fprintf(f, "%s=%s\n", k.c_str(), v.c_str());
    }
    const bool ok = std::fflush(f) == 0;
    std::fclose(f);
    if (!ok || std::rename(temp.c_str(), file.c_str()) != 0) {
        unlink(temp.c_str());
        return false;
    }
    return true;
}

} // namespace shell
