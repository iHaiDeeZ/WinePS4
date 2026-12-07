// The Library's "Start without Steam" (v01.23): a Steam game the user owns and installed through Steam
// on the console, started without the Steam client (which with its web helper takes much of the PS4's
// memory and two of its 7 processes). gbe_fork's steam_api.dll / steam_api64.dll (LGPL-3.0, built by
// scripts/build-gbe.ps1, in the package's /app0/wine/gbe) answer the game's Steam calls. They and their
// steam_settings go in C:\ProgramData\WinePS4\nosteam\<appid>; the game's own folder isn't touched:
// Wine's ntdll loads steam_api from that folder for the game's process (WINEPS4_STEAM_API_DIR).
//
// Its settings, made from what Steam keeps on the console: the appid (the app manifest), the account
// (config/loginusers.vdf: the last one signed in, its Steam ID and name), the game's language and its DLC
// installed through Steam (the manifest), the program Steam starts and its arguments (appcache/
// appinfo.vdf, the launch options). Steam Cloud's files go where Steam keeps them, Steam\userdata\
// <account>\<appid>\remote (gbe_fork's GseSavePath), so both ways of starting share them; a game's own
// save files go where it always puts them.
#pragma once

#include <string>
#include <vector>

namespace shell {

// A Windows path (C:\...) as the console's file, its names' case as on the disk (desktop.cpp's)
using NoSteamResolver = std::string (*)(const std::string &);

// A program a Steam game can be started with: Steam's launch options (appinfo.vdf) first, then the
// other programs in its folder
struct SteamProgram {
    std::string exe;      // console path
    std::string args;     // its arguments (a Windows command line's)
    std::string workdir;  // console path of the folder it starts in ("": its own)
    std::string label;    // "Steam's launch option", the option's description, "in its folder"
};
std::vector<SteamProgram> steam_programs(NoSteamResolver resolve, const std::string &appid, const std::string &folder);

// What starting it without Steam runs, and with what
struct NoSteamStart {
    std::vector<std::string> args;  // the program (console path), then its arguments
    std::vector<std::string> env;   // KEY=VALUE for its process
    std::string program;            // the program, for messages
    std::string saves;              // where Steam Cloud's files go (Windows path), for messages
    std::string account;            // the account's name it plays as
    std::string error;              // why it can't ("" it can)
};
// Makes the game's gbe_fork folder and settings (written again each time from what Steam has) and says
// what to run. exe: a program chosen on the game settings page ("": Steam's launch option).
NoSteamStart nosteam_prepare(NoSteamResolver resolve, const std::string &appid, const std::string &folder,
                             const std::string &manifest, const std::string &exe);

// The program's file is wrapped by Steam's own DRM (a ".bind" section): it asks the Steam client
// itself, so it needs Start with Steam
bool exe_needs_steam_client(const std::string &exe);

// The folder (console path) gbe_fork's files for appid go in, and the package's gbe_fork DLLs
std::string nosteam_folder(const std::string &appid);
bool nosteam_available();

} // namespace shell
