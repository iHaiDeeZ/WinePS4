// WinePS4's Windows components (v01.47): Library > Windows components, what winetricks does on a PC.
//
// The list is a catalog: /app0/wine/tricks.txt (app/tricks/tricks.txt) and the user's own
// /data/WinePS4/tricks.txt in the same form (one with the same id takes the package's one's place). Each
// component names its files (address, size, sha256), a check that it is in place, and its steps.
// Installing one: the desktop downloads its files into TRICKS_DIR/downloads (d3d_download_files, checked),
// writes its steps to TRICKS_DIR/job.txt and runs /app0/wine/tricks.exe (app/tricks/tricks.c) in Windows,
// which does them and leaves status.txt (its step now), result.txt and tricks.log there.
#pragma once

#include <string>
#include <set>
#include <vector>

#include "d3dversions.h"

namespace shell {

extern const char *const TRICKS_DIR;           // /data/WinePS4/tricks
extern const char *const TRICKS_USER_CATALOG;  // /data/WinePS4/tricks.txt
extern const char *const TRICKS_EXE;           // /app0/wine/tricks.exe

struct Trick {
    std::string id, title, about;
    std::vector<DownloadFile> files;
    std::vector<std::string> installed;  // <folder>/<file> checks (* ?), any case
    std::vector<std::string> steps;      // "run vcredist.exe /q", for tricks.exe
    bool own = false;                    // from the user's catalog
};

struct TrickCatalog {
    std::vector<Trick> tricks;
    std::vector<std::string> problems;   // lines the catalogs had that weren't understood
};
TrickCatalog tricks_catalog();

// In place: each installed= check finds a file that is not one of Wine's own DLLs (a component without
// checks: tricks.exe finished it once, installed.txt)
bool trick_installed(const Trick &t);
bool trick_files_present(const Trick &t);
std::string trick_imports(const Trick &t, const std::set<std::string> &imports);
long long trick_download_bytes(const Trick &t);  // all its files
long long trick_missing_bytes(const Trick &t);   // the ones not downloaded yet (by size)

// job.txt for tricks.exe (and an old result.txt and status.txt away); what went wrong, or ""
std::string trick_write_job(const Trick &t);
std::string trick_status_line();          // tricks.exe's step now
bool trick_result(std::string &why);      // result.txt: ok, or false and why
void trick_record(const std::string &id); // installed.txt: it finished

long long tricks_downloads_bytes();
std::string tricks_delete_downloads();    // what went wrong, or ""

} // namespace shell
