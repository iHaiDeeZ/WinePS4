// WinePS4's other Direct3D versions and the user's own DLLs (v01.46).
//
// - Direct3D versions: DXVK (Direct3D 8 to 11) and VKD3D-Proton (Direct3D 12) releases, listed from GitHub
//   and downloaded on the console into /data/WinePS4/d3d/<the release's folder> (dxvk-2.7.1, vkd3d-proton-2.14.1),
//   each with x64 and x32 folders of DLLs. The package's own DXVK (in the prefix's system32/syswow64) is the
//   default; a game's settings (or the page for all programs) can pick another: WINEPS4_DXVK_VERSION /
//   WINEPS4_VKD3D_VERSION, the folder's name.
// - The user's DLLs: any .dll put in /data/WinePS4/dlls (FTP, or Files from a USB stick), in folders or not.
//   A game's settings can use some of them: WINEPS4_USER_DLLS, their console paths.
// As a program starts, port/ps4_main.c puts those files in WINEPS4_DLL_FILES and Wine's loader (ntdll
// loader.c, ps4_replace_system_dll) loads each one in place of the system's copy of a DLL of its name; the
// game's folder isn't touched.
#pragma once

#include <map>
#include <string>
#include <vector>

namespace shell {

extern const char *const D3D_DIR;        // /data/WinePS4/d3d
extern const char *const USER_DLLS_DIR;  // /data/WinePS4/dlls

enum class D3dKind { Dxvk = 0, Vkd3d = 1 };
constexpr int D3D_KINDS = 2;

struct D3dSource {
    const char *label;     // "DXVK"
    const char *what;      // "Direct3D 8 to 11"
    const char *repo;      // GitHub's owner/name
    const char *prefix;    // its releases' archive names start with it ("dxvk-")
    const char *suffix;    // and end with it (".tar.gz")
    const char *env;       // the variable a game's settings set (WINEPS4_DXVK_VERSION)
};
const D3dSource &d3d_source(D3dKind kind);

// A version downloaded before: its folder in D3D_DIR
struct InstalledVersion {
    std::string name;      // the folder's name (dxvk-2.7.1)
    long long bytes = 0;   // its DLLs'
    int dlls = 0;          // how many (x64 and x32)
    std::string date;      // when it was downloaded (version.txt), "" if unknown
};
std::vector<InstalledVersion> installed_versions(D3dKind kind);  // newest name first

// A release on GitHub that has an archive of the source's kind
struct Release {
    std::string tag;       // v2.7.1
    std::string date;      // 2025-07-30
    std::string asset;     // dxvk-2.7.1.tar.gz
    std::string url;       // its download address
    long long size = 0;    // the archive's bytes
    bool prerelease = false;
};

struct D3dStatus {
    bool running = false;            // a list or a download is on its way
    bool finished = false;           // one ended since d3d_acknowledge
    std::string title;               // "DXVK's releases", "Downloading dxvk-2.7.1"
    std::string step;                // "Downloading", "Unpacking"
    long long done = 0, total = 0;   // bytes
    std::string error;               // why it stopped, if it did
    std::string installed;           // the folder a download put in place
    bool listed[D3D_KINDS] = {};     // a list came for the kind
    std::vector<Release> releases[D3D_KINDS];
};

// GitHub's list of the source's releases, on a thread; false while another job runs
bool d3d_fetch_releases(D3dKind kind);
// Downloads the release's archive and unpacks its DLLs into D3D_DIR, on a thread
bool d3d_download(D3dKind kind, const Release &release);
D3dStatus d3d_status();
void d3d_acknowledge();
// (v01.47, Library > Windows components) One file of a component: saved as name in a folder; its size and
// sha256 (lower case) checked when given
struct DownloadFile {
    std::string name, url, sha256;
    long long size = 0;
};
// Downloads the files a folder doesn't have yet, or has with another checksum, one after another, on the
// same job as the versions (d3d_status: title, the file's step, progress over all of them). When all are
// there and right: finished with installed = tag
bool d3d_download_files(const std::string &title, const std::string &folder, const std::vector<DownloadFile> &files,
                        const std::string &tag);
// A file's sha256, lower-case hex ("" if it can't be read)
std::string file_sha256(const std::string &path);
// Deletes a downloaded version's folder; what went wrong, or ""
std::string d3d_delete(const std::string &name);
// The programs whose settings use a version (profile names, "every program" for the desktop's own)
std::map<std::string, std::vector<std::string>> d3d_users();

// A DLL in USER_DLLS_DIR
struct UserDll {
    std::string path;      // console path
    std::string file;      // its file name (d3d9.dll)
    std::string folder;    // the folder it is in, below USER_DLLS_DIR ("" at the top)
    int bits = 0;          // 32, 64, or 0 when it isn't a Windows DLL
    long long bytes = 0;
};
std::vector<UserDll> user_dlls();  // makes the folder (and a note in it) when missing

// 32 or 64 for a Windows program or DLL (its PE header's machine), 0 otherwise
int pe_bits(const std::string &path);

} // namespace shell
