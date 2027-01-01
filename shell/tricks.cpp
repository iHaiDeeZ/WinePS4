// WinePS4's Windows components (v01.47): see tricks.h.
#include "tricks.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <map>
#include <sstream>

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

// (a PC test build gives other folders)
#ifndef WINEPS4_DATA
#define WINEPS4_DATA "/data/WinePS4"
#endif
#ifndef WINEPS4_APP
#define WINEPS4_APP "/app0/wine"
#endif

namespace shell {

const char *const TRICKS_DIR = WINEPS4_DATA "/tricks";
const char *const TRICKS_USER_CATALOG = WINEPS4_DATA "/tricks.txt";
const char *const TRICKS_EXE = WINEPS4_APP "/tricks.exe";

namespace {

const char *const PACKAGE_CATALOG = WINEPS4_APP "/tricks.txt";
const char *const C_DRIVE = WINEPS4_DATA "/prefix/drive_c";
const char *const INSTALLED = WINEPS4_DATA "/tricks/installed.txt";

std::string lower(std::string s) {
    for (char &c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trim(const std::string &s) {
    const size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos)
        return "";
    return s.substr(a, s.find_last_not_of(" \t\r\n") - a + 1);
}

// * and ?, any case (as tricks.exe)
bool match(const char *pat, const char *name) {
    if (!*pat)
        return !*name;
    if (*pat == '*') {
        for (;; name++) {
            if (match(pat + 1, name))
                return true;
            if (!*name)
                return false;
        }
    }
    if (!*name)
        return false;
    if (*pat != '?' && std::tolower(static_cast<unsigned char>(*pat)) != std::tolower(static_cast<unsigned char>(*name)))
        return false;
    return match(pat + 1, name + 1);
}

bool read_file(const std::string &path, std::string &out) {
    FILE *f = std::fopen(path.c_str(), "rb");
    if (!f)
        return false;
    char buffer[16384];
    size_t n;
    out.clear();
    while ((n = std::fread(buffer, 1, sizeof(buffer), f)) > 0)
        out.append(buffer, n);
    std::fclose(f);
    return true;
}

std::vector<std::string> lines_of(const std::string &text) {
    std::vector<std::string> lines;
    size_t at = 0;
    while (at < text.size()) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos)
            end = text.size();
        std::string line = text.substr(at, end - at);
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        lines.push_back(line);
        at = end + 1;
    }
    return lines;
}

bool good_id(const std::string &id) {
    return !id.empty() && id.size() < 64 && std::all_of(id.begin(), id.end(), [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-' || c == '.';
    });
}

void parse(const std::string &path, bool own, std::vector<Trick> &out, std::vector<std::string> &problems) {
    std::string text;
    if (!read_file(path, text))
        return;
    const std::string where = own ? "tricks.txt" : "the package's tricks.txt";
    Trick *cur = nullptr;
    std::vector<Trick> got;
    int n = 0;
    for (const std::string &raw : lines_of(text)) {
        n++;
        const std::string line = trim(raw);
        if (line.empty() || line[0] == '#')
            continue;
        const auto problem = [&](const std::string &what) { problems.push_back(where + " line " + std::to_string(n) + ": " + what); };
        if (line.front() == '[' && line.back() == ']') {
            const std::string id = trim(line.substr(1, line.size() - 2));
            if (!good_id(id)) {
                problem("\"" + id + "\" is not a name of letters, digits, _ - or .");
                cur = nullptr;
                continue;
            }
            got.push_back(Trick{});
            cur = &got.back();
            cur->id = id, cur->own = own;
            continue;
        }
        const size_t eq = line.find('=');
        if (eq == std::string::npos) {
            problem("not key = value");
            continue;
        }
        if (!cur) {
            problem("before any [id]");
            continue;
        }
        const std::string key = lower(trim(line.substr(0, eq))), value = trim(line.substr(eq + 1));
        if (key == "title") {
            cur->title = value;
        } else if (key == "about") {
            cur->about = value;
        } else if (key == "installed") {
            cur->installed.push_back(value);
        } else if (key == "file") {
            char name[512], size[64], sha[128], url[2048];
            DownloadFile f;
            if (std::sscanf(value.c_str(), "%511s %63s %127s %2047s", name, size, sha, url) != 4) {
                problem("file = wants <saved as> <size> <sha256> <address>");
                continue;
            }
            f.name = name, f.url = url;
            f.size = std::strcmp(size, "-") ? std::atoll(size) : 0;
            f.sha256 = std::strcmp(sha, "-") ? lower(sha) : "";
            if (!f.sha256.empty() && (f.sha256.size() != 64 || f.sha256.find_first_not_of("0123456789abcdef") != std::string::npos)) {
                problem("file = " + f.name + ": the sha256 is not 64 hex digits");
                continue;
            }
            cur->files.push_back(f);
        } else if (key == "run" || key == "extract" || key == "copy" || key == "font" || key == "override" || key == "regsvr32") {
            cur->steps.push_back(key + " " + value);
        } else {
            problem("\"" + key + "\" is not a key this knows");
        }
    }
    for (Trick &t : got) {
        if (t.title.empty())
            t.title = t.id;
        if (t.steps.empty()) {
            problems.push_back(where + ": [" + t.id + "] has no steps");
            continue;
        }
        auto same = std::find_if(out.begin(), out.end(), [&](const Trick &o) { return o.id == t.id; });
        if (same != out.end())
            *same = t;
        else
            out.push_back(t);
    }
}

// a check's path on the console: its folder word, then each part matched in any case (* ?)
bool check_finds(const std::string &spec, bool &found_native) {
    static const std::map<std::string, std::string> roots = {
        {"system32", "windows/system32"}, {"syswow64", "windows/syswow64"}, {"fonts", "windows/fonts"},
        {"windows", "windows"}, {"programs", "program files"}, {"programs32", "program files (x86)"}};
    const size_t slash = spec.find('/');
    const auto root = roots.find(lower(spec.substr(0, slash)));
    if (root == roots.end() || slash == std::string::npos)
        return false;
    std::vector<std::string> parts;
    std::string all = root->second + "/" + spec.substr(slash + 1);
    for (size_t at = 0; at <= all.size();) {
        size_t end = all.find('/', at);
        if (end == std::string::npos)
            end = all.size();
        if (end > at)
            parts.push_back(all.substr(at, end - at));
        at = end + 1;
    }
    std::vector<std::string> now = {C_DRIVE};
    for (const std::string &part : parts) {
        std::vector<std::string> next;
        for (const std::string &dir : now) {
            DIR *d = opendir(dir.c_str());
            if (!d)
                continue;
            struct stat st;  // (inode 0: a deleted file's record, or a network folder's file; NOTES.md, v01.66)
            while (dirent *e = readdir(d))
                if (std::strcmp(e->d_name, ".") && std::strcmp(e->d_name, "..") && match(part.c_str(), e->d_name) &&
                    (e->d_ino || !lstat((dir + "/" + e->d_name).c_str(), &st)))
                    next.push_back(dir + "/" + e->d_name);
            closedir(d);
        }
        now.swap(next);
    }
    found_native = false;
    for (const std::string &path : now) {
        char head[80] = {};
        FILE *f = std::fopen(path.c_str(), "rb");
        if (!f)
            continue;
        const size_t n = std::fread(head, 1, sizeof(head), f);
        std::fclose(f);
        if (n == sizeof(head) && std::memcmp(head + 64, "Wine builtin DLL", 16))
            found_native = true;
    }
    return !now.empty();
}

bool recorded(const std::string &id) {
    std::string text;
    if (!read_file(INSTALLED, text))
        return false;
    for (const std::string &line : lines_of(text))
        if (line.substr(0, line.find(' ')) == id)
            return true;
    return false;
}

bool write_atomic(const std::string &path, const std::string &text) {
    const std::string tmp = path + ".tmp";
    FILE *f = std::fopen(tmp.c_str(), "wb");
    if (!f)
        return false;
    const bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
    if (std::fclose(f) != 0 || !ok || rename(tmp.c_str(), path.c_str())) {
        unlink(tmp.c_str());
        return false;
    }
    return true;
}

std::string downloads_dir() { return std::string(TRICKS_DIR) + "/downloads"; }

} // namespace

TrickCatalog tricks_catalog() {
    TrickCatalog c;
    parse(PACKAGE_CATALOG, false, c.tricks, c.problems);
    parse(TRICKS_USER_CATALOG, true, c.tricks, c.problems);
    return c;
}

// Most recipes already name the DLLs in their override steps.
std::string trick_imports(const Trick &t, const std::set<std::string> &imports) {
    if (imports.empty())
        return {};
    std::set<std::string> modules;
    for (const std::string &step : t.steps) {
        if (step.rfind("override ", 0))
            continue;
        std::istringstream words(step);
        std::string name;
        words >> name >> name; // verb and load order
        while (words >> name)
            modules.insert(lower(name));
    }
    if (t.id == "openal")
        modules.insert("openal32");
    if (t.id == "physx")
        modules.insert("physxloader");
    if (t.id.rfind("vcrun", 0) == 0) {
        static const std::map<std::string, std::string> versions = {
            {"2005", "80"}, {"2008", "90"}, {"2010", "100"}, {"2012", "110"}, {"2013", "120"}, {"2022", "140"}};
        const auto v = versions.find(t.id.substr(5));
        if (v != versions.end()) {
            modules.insert("mfc" + v->second);
            modules.insert("mfc" + v->second + "u");
        }
    }
    std::string result;
    for (const auto &name : modules)
        if (imports.count(name))
            result += (result.empty() ? "" : ", ") + name + ".dll";
    return result;
}

bool trick_installed(const Trick &t) {
    // A DLL-only install can supply all the same markers without running MSI.
    if (t.installed.empty())
        return recorded(t.id);
    if ((t.id == "vcrun2010" || t.id == "vcrun2012" || t.id == "vcrun2013" || t.id == "vcrun2022") && !recorded(t.id))
        return false;
    return trick_files_present(t);
}

bool trick_files_present(const Trick &t) {
    for (const std::string &spec : t.installed) {
        bool native = false;
        if (!check_finds(spec, native) || !native)
            return false;
    }
    return true;
}

long long trick_download_bytes(const Trick &t) {
    long long n = 0;
    for (const DownloadFile &f : t.files)
        n += f.size > 0 ? f.size : 0;
    return n;
}

long long trick_missing_bytes(const Trick &t) {
    long long n = 0;
    for (const DownloadFile &f : t.files) {
        struct stat st;
        const std::string path = downloads_dir() + "/" + f.name;
        if (stat(path.c_str(), &st) || st.st_size == 0 || (f.size > 0 && st.st_size != f.size))
            n += f.size > 0 ? f.size : 1;
    }
    return n;
}

std::string trick_write_job(const Trick &t) {
    mkdir(TRICKS_DIR, 0777);
    std::string text = "id=" + t.id + "\ntitle=" + t.title + "\n";
    for (const std::string &s : t.steps)
        text += "step=" + s + "\n";
    unlink((std::string(TRICKS_DIR) + "/result.txt").c_str());
    unlink((std::string(TRICKS_DIR) + "/status.txt").c_str());
    if (!write_atomic(std::string(TRICKS_DIR) + "/job.txt", text))
        return std::string("Could not write ") + TRICKS_DIR + "/job.txt.";
    return "";
}

std::string trick_status_line() {
    std::string text;
    if (!read_file(std::string(TRICKS_DIR) + "/status.txt", text))
        return "";
    return trim(text.substr(0, text.find('\n')));
}

bool trick_result(std::string &why) {
    std::string text;
    if (!read_file(std::string(TRICKS_DIR) + "/result.txt", text)) {
        why = "tricks.exe ended without saying how it went.";
        return false;
    }
    const std::vector<std::string> lines = lines_of(text);
    if (!lines.empty() && trim(lines[0]) == "ok")
        return true;
    why.clear();
    for (size_t i = 1; i < lines.size(); i++)
        if (!trim(lines[i]).empty())
            why += (why.empty() ? "" : "\n") + trim(lines[i]);
    if (why.empty())
        why = "It did not work.";
    return false;
}

void trick_record(const std::string &id) {
    std::string text, out;
    read_file(INSTALLED, text);
    for (const std::string &line : lines_of(text))
        if (!line.empty() && line.substr(0, line.find(' ')) != id)
            out += line + "\n";
    char date[32];
    const std::time_t now = std::time(nullptr);
    std::strftime(date, sizeof(date), "%Y-%m-%d", std::localtime(&now));
    out += id + " " + date + "\n";
    mkdir(TRICKS_DIR, 0777);
    write_atomic(INSTALLED, out);
}

long long tricks_downloads_bytes() {
    long long n = 0;
    const std::string dir = downloads_dir();
    if (DIR *d = opendir(dir.c_str())) {
        while (dirent *e = readdir(d)) {
            struct stat st;
            if (!stat((dir + "/" + e->d_name).c_str(), &st) && S_ISREG(st.st_mode))
                n += st.st_size;
        }
        closedir(d);
    }
    return n;
}

std::string tricks_delete_downloads() {
    const std::string dir = downloads_dir();
    std::string error;
    if (DIR *d = opendir(dir.c_str())) {
        while (dirent *e = readdir(d)) {
            struct stat st;
            const std::string path = dir + "/" + e->d_name;
            if (!stat(path.c_str(), &st) && S_ISREG(st.st_mode) && unlink(path.c_str()) && error.empty())
                error = std::string("Could not delete ") + e->d_name + ".";
        }
        closedir(d);
    }
    rmdir(dir.c_str());
    return error;
}

} // namespace shell
