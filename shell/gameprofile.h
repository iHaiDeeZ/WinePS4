// WinePS4's per-game settings (v01.23): a small profile for each program, by its file name, in
// /data/WinePS4/profiles/<name, lower case>.ini (gtaiv.exe.ini). The Library's game settings page writes
// it; the program's process reads it as it starts (port/ps4_main.c program_profile):
//   [env]   KEY=VALUE environment variables over the desktop's ones (KEY= alone: taken away)
//   [dxvk]  dxvk.conf lines, given to DXVK as DXVK_CONFIG
// A line starting with '#' or ';' is a comment (kept where it was). An empty profile is no file.
#pragma once

#include <string>
#include <utility>
#include <vector>

namespace shell {

extern const char *const PROFILES_DIR;  // /data/WinePS4/profiles

struct GameProfile {
    std::string name;                                       // the program's file name, lower case (gtaiv.exe)
    std::vector<std::pair<std::string, std::string>> env;   // [env], in the file's order
    std::vector<std::string> dxvk;                          // [dxvk] lines (key = value)
    std::vector<std::string> comments;                      // other lines kept as they were (at the top)

    bool has_env(const std::string &key) const;
    std::string env_value(const std::string &key) const;    // "" when it isn't there
    void set_env(const std::string &key, const std::string &value);  // added, or changed where it is
    void remove_env(const std::string &key);
    // a dxvk.conf option's value (the text after '='), "" when not set; set "" removes it
    std::string dxvk_value(const std::string &key) const;
    void set_dxvk(const std::string &key, const std::string &value);
    bool empty() const { return env.empty() && dxvk.empty(); }
};

// The profile's file for a program (a console path or a file name)
std::string profile_file(const std::string &program);
// The program's profile (empty, its name set, when it has none)
GameProfile profile_load(const std::string &program);
// Written whole beside it and then put in its place; an empty one deletes the file. False when it
// could not be written.
bool profile_save(const GameProfile &profile);
// The lower-case file name a program's profile goes by
std::string profile_name(const std::string &program);

} // namespace shell
