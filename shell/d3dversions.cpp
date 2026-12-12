// WinePS4's other Direct3D versions and the user's own DLLs (v01.46): see d3dversions.h.
#include "d3dversions.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>
#include <mutex>
#include <thread>

#include <curl/curl.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>
#include <zstd.h>

// (a PC test build gives other folders)
#ifndef WINEPS4_DATA
#define WINEPS4_DATA "/data/WinePS4"
#endif
#ifndef WINEPS4_CA_FILE
#define WINEPS4_CA_FILE "/app0/wine/share/ca-certificates.crt"  // (app/package.sh: Wine's TLS uses it too)
#endif

namespace shell {

const char *const D3D_DIR = WINEPS4_DATA "/d3d";
const char *const USER_DLLS_DIR = WINEPS4_DATA "/dlls";

namespace {

const char *const CA_FILE = WINEPS4_CA_FILE;
const char *const PROFILES = WINEPS4_DATA "/profiles";

const D3dSource SOURCES[D3D_KINDS] = {
    {"DXVK", "Direct3D 8 to 11", "doitsujin/dxvk", "dxvk-", ".tar.gz", "WINEPS4_DXVK_VERSION"},
    {"VKD3D-Proton", "Direct3D 12", "HansKristian-Work/vkd3d-proton", "vkd3d-proton-", ".tar.zst", "WINEPS4_VKD3D_VERSION"},
};

std::mutex lock;
D3dStatus status;
long long progress_base = 0, progress_total = 0;  // (several files: the bytes before this one, all of them)

std::string lower(std::string s) {
    for (char &ch : s)
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return s;
}

bool ends_with(const std::string &s, const std::string &suffix) {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool is_dir(const std::string &path) {
    struct stat st;
    return !stat(path.c_str(), &st) && S_ISDIR(st.st_mode);
}

long long file_size(const std::string &path) {
    struct stat st;
    return !stat(path.c_str(), &st) && S_ISREG(st.st_mode) ? static_cast<long long>(st.st_size) : -1;
}

// A name the archive may give a folder or file: letters, digits and . _ + - (no "..", no leading dot)
bool plain_name(const std::string &name) {
    if (name.empty() || name.size() > 100 || name[0] == '.')
        return false;
    return std::all_of(name.begin(), name.end(), [](char ch) {
        return std::isalnum(static_cast<unsigned char>(ch)) || ch == '.' || ch == '_' || ch == '+' || ch == '-';
    });
}

// The folder and all below it gone; false when something stayed
bool remove_tree(const std::string &path) {
    struct stat st;
    if (lstat(path.c_str(), &st))
        return true;
    if (!S_ISDIR(st.st_mode))
        return !unlink(path.c_str());
    bool ok = true;
    if (DIR *d = opendir(path.c_str())) {
        while (const dirent *e = readdir(d)) {
            if (!std::strcmp(e->d_name, ".") || !std::strcmp(e->d_name, ".."))
                continue;
            ok = remove_tree(path + "/" + e->d_name) && ok;
        }
        closedir(d);
    }
    return !rmdir(path.c_str()) && ok;
}

// "2.10.1" after "2.9": numbers compared as numbers
bool natural_less(const std::string &a, const std::string &b) {
    size_t i = 0, j = 0;
    while (i < a.size() && j < b.size()) {
        if (std::isdigit(static_cast<unsigned char>(a[i])) && std::isdigit(static_cast<unsigned char>(b[j]))) {
            size_t ie = i, je = j;
            while (ie < a.size() && std::isdigit(static_cast<unsigned char>(a[ie]))) ie++;
            while (je < b.size() && std::isdigit(static_cast<unsigned char>(b[je]))) je++;
            const unsigned long long x = std::strtoull(a.substr(i, ie - i).c_str(), nullptr, 10);
            const unsigned long long y = std::strtoull(b.substr(j, je - j).c_str(), nullptr, 10);
            if (x != y)
                return x < y;
            i = ie, j = je;
        } else {
            const char x = static_cast<char>(std::tolower(static_cast<unsigned char>(a[i])));
            const char y = static_cast<char>(std::tolower(static_cast<unsigned char>(b[j])));
            if (x != y)
                return x < y;
            i++, j++;
        }
    }
    return a.size() - i < b.size() - j;
}

std::string today() {
    const time_t t = time(nullptr);
    struct tm tm;
    char text[32];
    gmtime_r(&t, &tm);
    strftime(text, sizeof text, "%Y-%m-%d", &tm);
    return text;
}

// --- GitHub's answer: JSON ---------------------------------------------------------------------------

struct Json {
    enum Type { Null, Bool, Number, String, Array, Object } type = Null;
    bool b = false;
    double n = 0;
    std::string s;
    std::vector<Json> a;
    std::vector<std::pair<std::string, Json>> o;

    const Json *get(const char *key) const {
        for (const auto &[k, v] : o)
            if (k == key)
                return &v;
        return nullptr;
    }
    std::string text(const char *key) const {
        const Json *v = get(key);
        return v && v->type == String ? v->s : std::string();
    }
};

struct JsonParser {
    const char *p, *end;

    void space() {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r'))
            p++;
    }
    static void utf8(std::string &out, unsigned int c) {
        if (c < 0x80) {
            out += static_cast<char>(c);
        } else if (c < 0x800) {
            out += static_cast<char>(0xc0 | (c >> 6));
            out += static_cast<char>(0x80 | (c & 0x3f));
        } else if (c < 0x10000) {
            out += static_cast<char>(0xe0 | (c >> 12));
            out += static_cast<char>(0x80 | ((c >> 6) & 0x3f));
            out += static_cast<char>(0x80 | (c & 0x3f));
        } else {
            out += static_cast<char>(0xf0 | (c >> 18));
            out += static_cast<char>(0x80 | ((c >> 12) & 0x3f));
            out += static_cast<char>(0x80 | ((c >> 6) & 0x3f));
            out += static_cast<char>(0x80 | (c & 0x3f));
        }
    }
    bool hex4(unsigned int &c) {
        if (end - p < 4)
            return false;
        c = 0;
        for (int k = 0; k < 4; k++, p++) {
            const char h = *p;
            c <<= 4;
            if (h >= '0' && h <= '9') c |= static_cast<unsigned int>(h - '0');
            else if (h >= 'a' && h <= 'f') c |= static_cast<unsigned int>(h - 'a' + 10);
            else if (h >= 'A' && h <= 'F') c |= static_cast<unsigned int>(h - 'A' + 10);
            else return false;
        }
        return true;
    }
    bool string(std::string &out) {
        if (p >= end || *p != '"')
            return false;
        p++;
        while (p < end && *p != '"') {
            if (*p != '\\') {
                out += *p++;
                continue;
            }
            if (++p >= end)
                return false;
            const char e = *p++;
            switch (e) {
            case 'n': out += '\n'; break;
            case 't': out += '\t'; break;
            case 'r': out += '\r'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'u': {
                unsigned int c;
                if (!hex4(c))
                    return false;
                if (c >= 0xd800 && c < 0xdc00 && end - p >= 6 && p[0] == '\\' && p[1] == 'u') {
                    p += 2;
                    unsigned int low;
                    if (!hex4(low))
                        return false;
                    c = 0x10000 + ((c - 0xd800) << 10) + (low - 0xdc00);
                }
                utf8(out, c);
                break;
            }
            default: out += e; break;  // (\" \\ \/)
            }
        }
        if (p >= end)
            return false;
        p++;
        return true;
    }
    bool value(Json &v, int depth) {
        if (depth > 64)
            return false;
        space();
        if (p >= end)
            return false;
        if (*p == '{') {
            v.type = Json::Object;
            p++;
            space();
            if (p < end && *p == '}')
                return ++p, true;
            for (;;) {
                std::string key;
                space();
                if (!string(key))
                    return false;
                space();
                if (p >= end || *p != ':')
                    return false;
                p++;
                v.o.emplace_back(std::move(key), Json{});
                if (!value(v.o.back().second, depth + 1))
                    return false;
                space();
                if (p < end && *p == ',') {
                    p++;
                    continue;
                }
                if (p < end && *p == '}')
                    return ++p, true;
                return false;
            }
        }
        if (*p == '[') {
            v.type = Json::Array;
            p++;
            space();
            if (p < end && *p == ']')
                return ++p, true;
            for (;;) {
                v.a.emplace_back();
                if (!value(v.a.back(), depth + 1))
                    return false;
                space();
                if (p < end && *p == ',') {
                    p++;
                    continue;
                }
                if (p < end && *p == ']')
                    return ++p, true;
                return false;
            }
        }
        if (*p == '"') {
            v.type = Json::String;
            return string(v.s);
        }
        if (end - p >= 4 && !std::strncmp(p, "true", 4)) {
            v.type = Json::Bool, v.b = true, p += 4;
            return true;
        }
        if (end - p >= 5 && !std::strncmp(p, "false", 5)) {
            v.type = Json::Bool, v.b = false, p += 5;
            return true;
        }
        if (end - p >= 4 && !std::strncmp(p, "null", 4)) {
            v.type = Json::Null, p += 4;
            return true;
        }
        const char *start = p;
        while (p < end && (std::isdigit(static_cast<unsigned char>(*p)) || *p == '-' || *p == '+' || *p == '.' || *p == 'e' || *p == 'E'))
            p++;
        if (p == start)
            return false;
        v.type = Json::Number;
        v.n = std::strtod(std::string(start, p).c_str(), nullptr);
        return true;
    }
};

bool parse_json(const std::string &text, Json &out) {
    JsonParser parser{text.data(), text.data() + text.size()};
    return parser.value(out, 0);
}

// --- HTTPS ---------------------------------------------------------------------------------------------

void curl_start() {
    static std::once_flag once;
    std::call_once(once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

size_t to_string(char *data, size_t size, size_t n, void *user) {
    auto *out = static_cast<std::string *>(user);
    if (out->size() > (16u << 20))  // (GitHub's list is well under that)
        return 0;
    out->append(data, size * n);
    return size * n;
}

size_t to_file(char *data, size_t size, size_t n, void *user) {
    return std::fwrite(data, size, n, static_cast<FILE *>(user)) * size;
}

int progress(void *, curl_off_t total, curl_off_t now, curl_off_t, curl_off_t) {
    std::lock_guard guard(lock);
    if (progress_total > 0)
        status.total = progress_total;
    else if (total > 0)
        status.total = total;
    status.done = progress_base + now;
    return 0;
}

// A GET of url (to text, or to file); what went wrong, or ""
std::string http_get(const std::string &url, std::string *text, FILE *file, bool api) {
    curl_start();
    CURL *easy = curl_easy_init();
    if (!easy)
        return "The network library could not start.";
    char error[CURL_ERROR_SIZE] = "";
    struct curl_slist *headers = nullptr;
    if (api) {
        headers = curl_slist_append(headers, "Accept: application/vnd.github+json");
        headers = curl_slist_append(headers, "X-GitHub-Api-Version: 2022-11-28");
    }
    curl_easy_setopt(easy, CURLOPT_URL, url.c_str());
    curl_easy_setopt(easy, CURLOPT_ERRORBUFFER, error);
    curl_easy_setopt(easy, CURLOPT_USERAGENT, "WinePS4");
    curl_easy_setopt(easy, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(easy, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(easy, CURLOPT_MAXREDIRS, 8L);
    curl_easy_setopt(easy, CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(easy, CURLOPT_CONNECTTIMEOUT, 20L);
    curl_easy_setopt(easy, CURLOPT_LOW_SPEED_LIMIT, 512L);  // (stalled a minute: given up)
    curl_easy_setopt(easy, CURLOPT_LOW_SPEED_TIME, 60L);
    curl_easy_setopt(easy, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(easy, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(easy, CURLOPT_CAINFO, CA_FILE);
    curl_easy_setopt(easy, CURLOPT_ACCEPT_ENCODING, "");
    if (text) {
        curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, to_string);
        curl_easy_setopt(easy, CURLOPT_WRITEDATA, text);
    } else {
        curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, to_file);
        curl_easy_setopt(easy, CURLOPT_WRITEDATA, file);
    }
    curl_easy_setopt(easy, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(easy, CURLOPT_XFERINFOFUNCTION, progress);
    const CURLcode r = curl_easy_perform(easy);
    long code = 0;
    curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(easy);
    curl_slist_free_all(headers);
    if (r == CURLE_OK)
        return "";
    if (r == CURLE_HTTP_RETURNED_ERROR) {
        if (api && (code == 403 || code == 429))
            return "GitHub turned the request down (HTTP " + std::to_string(code) +
                   "): it allows 60 lists an hour without an account. Try again later.";
        return "The server answered HTTP " + std::to_string(code) + ".";
    }
    if (r == CURLE_WRITE_ERROR)
        return "The file could not be written (is the PS4's storage full?).";
    return std::string(error[0] ? error : curl_easy_strerror(r)) + ".";
}

// --- Archives: .tar.gz and .tar.zst --------------------------------------------------------------------

struct Stream {
    virtual ~Stream() = default;
    virtual long read(void *buffer, size_t n) = 0;  // bytes, 0 at the end, -1 on an error
};

struct GzStream : Stream {
    gzFile f;
    explicit GzStream(const std::string &path) : f(gzopen(path.c_str(), "rb")) {}
    ~GzStream() override {
        if (f)
            gzclose(f);
    }
    long read(void *buffer, size_t n) override { return f ? gzread(f, buffer, static_cast<unsigned int>(n)) : -1; }
};

struct ZstdStream : Stream {
    FILE *f;
    ZSTD_DCtx *d = ZSTD_createDCtx();
    std::vector<char> data = std::vector<char>(1 << 17);
    ZSTD_inBuffer in{nullptr, 0, 0};
    bool eof = false;
    explicit ZstdStream(const std::string &path) : f(std::fopen(path.c_str(), "rb")) { in.src = data.data(); }
    ~ZstdStream() override {
        if (f)
            std::fclose(f);
        ZSTD_freeDCtx(d);
    }
    long read(void *buffer, size_t n) override {
        if (!f || !d)
            return -1;
        ZSTD_outBuffer out{buffer, n, 0};
        while (out.pos == 0) {
            if (in.pos == in.size && !eof) {
                in.size = std::fread(data.data(), 1, data.size(), f);
                in.pos = 0;
                if (in.size == 0)
                    eof = true;
            }
            const size_t r = ZSTD_decompressStream(d, &out, &in);
            if (ZSTD_isError(r))
                return -1;
            if (out.pos == 0 && eof)
                return 0;
        }
        return static_cast<long>(out.pos);
    }
};

bool read_full(Stream &in, char *buffer, size_t n) {
    size_t got = 0;
    while (got < n) {
        const long r = in.read(buffer + got, n - got);
        if (r <= 0)
            return false;
        got += static_cast<size_t>(r);
    }
    return true;
}

// A tar header's octal (or GNU base-256) number
long long tar_number(const char *field, size_t len) {
    if (static_cast<unsigned char>(field[0]) & 0x80) {
        long long v = 0;
        for (size_t i = 1; i < len; i++)
            v = (v << 8) | static_cast<unsigned char>(field[i]);
        return v;
    }
    long long v = 0;
    for (size_t i = 0; i < len && field[i]; i++)
        if (field[i] >= '0' && field[i] <= '7')
            v = v * 8 + (field[i] - '0');
    return v;
}

std::string tar_field(const char *field, size_t len) { return std::string(field, strnlen(field, len)); }

// Copies n bytes of the archive to path (or past them when path is ""), then the padding to 512
bool tar_data(Stream &in, long long n, const std::string &path) {
    FILE *out = path.empty() ? nullptr : std::fopen(path.c_str(), "wb");
    if (!path.empty() && !out)
        return false;
    char buffer[65536];
    long long left = (n + 511) & ~511LL, data = n;
    bool ok = true;
    while (left > 0) {
        const size_t chunk = static_cast<size_t>(std::min<long long>(left, sizeof buffer));
        if (!read_full(in, buffer, chunk)) {
            ok = false;
            break;
        }
        if (out && data > 0) {
            const size_t keep = static_cast<size_t>(std::min<long long>(data, static_cast<long long>(chunk)));
            if (std::fwrite(buffer, 1, keep, out) != keep)
                ok = false;
            data -= static_cast<long long>(keep);
        }
        left -= static_cast<long long>(chunk);
    }
    if (out && std::fclose(out) != 0)
        ok = false;
    return ok;
}

std::vector<std::string> split_path(std::string name) {
    while (name.rfind("./", 0) == 0)
        name.erase(0, 2);
    std::vector<std::string> parts;
    size_t at = 0;
    while (at <= name.size()) {
        const size_t slash = name.find('/', at);
        const std::string part = name.substr(at, slash == std::string::npos ? std::string::npos : slash - at);
        if (!part.empty())
            parts.push_back(part);
        if (slash == std::string::npos)
            break;
        at = slash + 1;
    }
    return parts;
}

// The archive's DLLs (root/x64/*.dll, root/x32/*.dll, VKD3D-Proton's root/x86/*.dll) into D3D_DIR/<root>.part/
// x64 and x32. Its root folder's name (fallback when its DLLs are at the top), or "" and error.
std::string unpack(Stream &in, const std::string &fallback, int &written, std::string &error) {
    char header[512];
    std::string long_name, root;
    written = 0;
    const auto fail = [&](const std::string &why) {
        error = why;
        if (!root.empty())
            remove_tree(std::string(D3D_DIR) + "/" + root + ".part");
        return std::string();
    };
    for (;;) {
        if (!read_full(in, header, sizeof header)) {
            if (written > 0)  // (no end blocks: the DLLs are all there anyway)
                break;
            return fail("The archive could not be read (cut short or not a tar).");
        }
        if (std::all_of(header, header + sizeof header, [](char ch) { return ch == 0; }))
            break;
        std::string name;
        if (!long_name.empty()) {
            name = long_name;
            long_name.clear();
        } else {
            name = tar_field(header, 100);
            if (!std::memcmp(header + 257, "ustar", 5) && header[345])
                name = tar_field(header + 345, 155) + "/" + name;
        }
        const long long size = tar_number(header + 124, 12);
        const char type = header[156];
        if (size < 0 || size > (1LL << 32)) {
            return fail("The archive has a broken entry.");
        }
        if (type == 'L') {  // (GNU: the next entry's long name)
            std::string text(static_cast<size_t>((size + 511) & ~511LL), '\0');
            if (!read_full(in, text.data(), text.size())) {
                return fail("The archive was cut short.");
            }
            long_name = tar_field(text.data(), static_cast<size_t>(size));
            continue;
        }
        const std::vector<std::string> parts = split_path(name);
        std::string folder, arch, file;
        if (parts.size() == 3)
            folder = parts[0], arch = lower(parts[1]), file = parts[2];
        else if (parts.size() == 2)
            folder = fallback, arch = lower(parts[0]), file = parts[1];
        const bool dll = (type == '0' || type == '\0') && (arch == "x64" || arch == "x32" || arch == "x86") &&
                         ends_with(lower(file), ".dll") && plain_name(file) && plain_name(folder);
        std::string target;
        if (dll) {
            if (root.empty()) {
                root = folder;
                const std::string part = std::string(D3D_DIR) + "/" + root + ".part";
                remove_tree(part);
                mkdir(D3D_DIR, 0777);
                if (mkdir(part.c_str(), 0777) || mkdir((part + "/x64").c_str(), 0777) || mkdir((part + "/x32").c_str(), 0777)) {
                    return fail("Could not make " + part + ".");
                }
            }
            if (folder == root)
                target = std::string(D3D_DIR) + "/" + root + ".part/" + (arch == "x64" ? "x64" : "x32") + "/" + file;
        }
        if (!tar_data(in, size, target)) {
            return fail(target.empty() ? "The archive was cut short." : "Could not write " + target + " (is the PS4's storage full?).");
        }
        if (!target.empty())
            written++;
    }
    if (written == 0) {
        return fail("There are no DLLs (x64, x32) in it.");
    }
    return root;
}

void finish(const std::string &error, const std::string &installed = "") {
    std::lock_guard guard(lock);
    status.running = false;
    status.finished = true;
    status.error = error;
    status.installed = installed;
}

void list_job(D3dKind kind) {
    const D3dSource &src = SOURCES[static_cast<int>(kind)];
    std::string text;
    std::string error = http_get(std::string("https://api.github.com/repos/") + src.repo + "/releases?per_page=60", &text, nullptr, true);
    Json root;
    if (error.empty() && (!parse_json(text, root) || root.type != Json::Array))
        error = "GitHub's answer could not be read.";
    std::vector<Release> releases;
    if (error.empty())
        for (const Json &r : root.a) {
            const Json *draft = r.get("draft");
            const Json *assets = r.get("assets");
            if ((draft && draft->b) || !assets || assets->type != Json::Array)
                continue;
            for (const Json &a : assets->a) {
                const std::string name = a.text("name"), l = lower(name);
                if (l.rfind(src.prefix, 0) != 0 || !ends_with(l, src.suffix) || l.find("native") != std::string::npos ||
                    l.find("steamrt") != std::string::npos || l.find("debug") != std::string::npos)
                    continue;
                Release rel;
                rel.tag = r.text("tag_name");
                rel.date = r.text("published_at").substr(0, 10);
                rel.asset = name;
                rel.url = a.text("browser_download_url");
                const Json *size = a.get("size");
                rel.size = size ? static_cast<long long>(size->n) : 0;
                const Json *pre = r.get("prerelease");
                rel.prerelease = pre && pre->b;
                if (rel.url.rfind("https://", 0) == 0)
                    releases.push_back(rel);
                break;
            }
        }
    if (error.empty() && releases.empty())
        error = std::string("GitHub listed no ") + src.label + " release with a " + src.suffix + " archive.";
    {
        std::lock_guard guard(lock);
        if (error.empty()) {
            status.releases[static_cast<int>(kind)] = releases;
            status.listed[static_cast<int>(kind)] = true;
        }
    }
    finish(error);
}

void download_job(D3dKind kind, Release rel) {
    const D3dSource &src = SOURCES[static_cast<int>(kind)];
    const std::string folder = std::string(D3D_DIR) + "/.download", archive = folder + "/" + rel.asset;
    mkdir(D3D_DIR, 0777);
    mkdir(folder.c_str(), 0777);
    FILE *f = std::fopen(archive.c_str(), "wb");
    if (!f)
        return finish("Could not write " + archive + ".");
    std::string error = http_get(rel.url, nullptr, f, false);
    if (std::fclose(f) != 0 && error.empty())
        error = "Could not write " + archive + " (is the PS4's storage full?).";
    if (!error.empty()) {
        unlink(archive.c_str());
        return finish(error);
    }
    {
        std::lock_guard guard(lock);
        status.step = "Unpacking";
    }
    std::unique_ptr<Stream> in;
    if (ends_with(lower(rel.asset), ".tar.zst"))
        in = std::make_unique<ZstdStream>(archive);
    else
        in = std::make_unique<GzStream>(archive);
    std::string fallback = rel.asset.substr(0, rel.asset.find(".tar"));
    int written = 0;
    const std::string root = unpack(*in, fallback, written, error);
    in.reset();
    unlink(archive.c_str());
    rmdir(folder.c_str());
    if (root.empty())
        return finish(error);
    const std::string part = std::string(D3D_DIR) + "/" + root + ".part", final_dir = std::string(D3D_DIR) + "/" + root;
    if (FILE *v = std::fopen((part + "/version.txt").c_str(), "w")) {
        std::fprintf(v, "# Downloaded by WinePS4 from %s's releases on GitHub\nsource=%s\ntag=%s\nasset=%s\nurl=%s\ndownloaded=%s\n",
                     src.label, src.repo, rel.tag.c_str(), rel.asset.c_str(), rel.url.c_str(), today().c_str());
        std::fclose(v);
    }
    remove_tree(final_dir);
    if (rename(part.c_str(), final_dir.c_str())) {
        remove_tree(part);
        return finish("Could not put " + root + " in place.");
    }
    finish("", root);
}

// --- SHA-256 (FIPS 180-4), for the downloads' checksums -----------------------------------------------

struct Sha256 {
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    unsigned char block[64];
    size_t used = 0;
    uint64_t bytes = 0;

    static uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

    void compress(const unsigned char *p) {
        static const uint32_t k[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
            0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
            0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
            0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
            0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
            0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
            0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
        uint32_t w[64], a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 16; i++)
            w[i] = uint32_t(p[i * 4]) << 24 | uint32_t(p[i * 4 + 1]) << 16 | uint32_t(p[i * 4 + 2]) << 8 | p[i * 4 + 3];
        for (int i = 16; i < 64; i++) {
            const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        for (int i = 0; i < 64; i++) {
            const uint32_t t1 = hh + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
            const uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            hh = g, g = f, f = e, e = d + t1, d = c, c = b, b = a, a = t1 + t2;
        }
        h[0] += a, h[1] += b, h[2] += c, h[3] += d, h[4] += e, h[5] += f, h[6] += g, h[7] += hh;
    }

    void add(const unsigned char *p, size_t n) {
        bytes += n;
        while (n) {
            const size_t take = std::min(n, sizeof(block) - used);
            std::memcpy(block + used, p, take);
            used += take, p += take, n -= take;
            if (used == sizeof(block)) {
                compress(block);
                used = 0;
            }
        }
    }

    std::string hex() {
        const uint64_t bits = bytes * 8;
        const unsigned char one = 0x80, zero = 0;
        add(&one, 1);
        while (used != 56)
            add(&zero, 1);
        unsigned char len[8];
        for (int i = 0; i < 8; i++)
            len[i] = static_cast<unsigned char>(bits >> (56 - 8 * i));
        add(len, 8);
        char out[65];
        for (int i = 0; i < 8; i++)
            std::snprintf(out + i * 8, 9, "%08x", h[i]);
        return out;
    }
};

// --- A component's files (Library > Windows components) ----------------------------------------------

bool file_right(const std::string &path, const DownloadFile &f) {
    struct stat st;
    if (stat(path.c_str(), &st) || !S_ISREG(st.st_mode) || st.st_size == 0 || (f.size > 0 && st.st_size != f.size))
        return false;
    return f.sha256.empty() || file_sha256(path) == lower(f.sha256);
}

void files_job(std::string folder, std::vector<DownloadFile> files, std::string tag) {
    // (its parents too: /data/WinePS4/tricks/downloads)
    for (size_t at = folder.find('/', 1); at != std::string::npos; at = folder.find('/', at + 1))
        mkdir(folder.substr(0, at).c_str(), 0777);
    mkdir(folder.c_str(), 0777);
    {
        std::lock_guard guard(lock);
        status.step = "Checking the files downloaded before";
    }
    std::vector<DownloadFile> need;
    long long total = 0;
    for (const DownloadFile &f : files) {
        if (!plain_name(f.name))
            return finish("The list names a file \"" + f.name + "\", which is not a plain file name.");
        if (std::any_of(need.begin(), need.end(), [&](const DownloadFile &n) { return n.name == f.name; }))
            continue;
        if (!file_right(folder + "/" + f.name, f)) {
            need.push_back(f);
            total += f.size > 0 ? f.size : 0;
        }
    }
    {
        std::lock_guard guard(lock);
        progress_total = total;
        progress_base = 0;
        status.done = 0;
        status.total = total;
    }
    for (size_t i = 0; i < need.size(); i++) {
        const DownloadFile &f = need[i];
        const std::string path = folder + "/" + f.name, part = path + ".part";
        {
            std::lock_guard guard(lock);
            status.step = "Downloading " + f.name + (need.size() > 1 ? " (" + std::to_string(i + 1) + " of " + std::to_string(need.size()) + ")" : "");
        }
        if (f.url.rfind("https://", 0) != 0)
            return finish(f.name + ": its address must start with https://.");
        FILE *out = std::fopen(part.c_str(), "wb");
        if (!out)
            return finish("Could not write " + part + ".");
        std::string error = http_get(f.url, nullptr, out, false);
        if (std::fclose(out) != 0 && error.empty())
            error = "Could not write " + part + " (is the PS4's storage full?).";
        if (error.empty()) {
            std::lock_guard guard(lock);
            status.step = "Checking " + f.name;
        }
        if (error.empty() && !file_right(part, f))
            error = f.name + " is not the file expected (its size or checksum differs): the address may now give another file.";
        if (error.empty() && rename(part.c_str(), path.c_str()))
            error = "Could not put " + f.name + " in place.";
        if (!error.empty()) {
            unlink(part.c_str());
            return finish(f.name + ": " + error);
        }
        std::lock_guard guard(lock);
        progress_base += f.size > 0 ? f.size : 0;
    }
    finish("", tag);
}

bool start(const std::string &title, const std::string &step) {
    std::lock_guard guard(lock);
    if (status.running)
        return false;
    progress_base = progress_total = 0;
    status.running = true;
    status.finished = false;
    status.title = title;
    status.step = step;
    status.done = status.total = 0;
    status.error.clear();
    status.installed.clear();
    return true;
}

} // namespace

const D3dSource &d3d_source(D3dKind kind) { return SOURCES[static_cast<int>(kind)]; }

std::vector<InstalledVersion> installed_versions(D3dKind kind) {
    const D3dSource &src = d3d_source(kind);
    std::vector<InstalledVersion> found;
    DIR *d = opendir(D3D_DIR);
    if (!d)
        return found;
    while (const dirent *e = readdir(d)) {
        const std::string name = e->d_name, l = lower(name);
        const std::string path = std::string(D3D_DIR) + "/" + name;
        if (name[0] == '.' || ends_with(l, ".part") || l.rfind(src.prefix, 0) != 0 || !is_dir(path))
            continue;
        // (VKD3D-Proton's names don't start with DXVK's "dxvk-"; nothing else is put here)
        InstalledVersion v;
        v.name = name;
        for (const char *arch : {"/x64", "/x32"})
            if (DIR *a = opendir((path + arch).c_str())) {
                while (const dirent *f = readdir(a))
                    if (ends_with(lower(f->d_name), ".dll")) {
                        v.dlls++;
                        v.bytes += std::max(0LL, file_size(path + arch + "/" + f->d_name));
                    }
                closedir(a);
            }
        if (FILE *t = std::fopen((path + "/version.txt").c_str(), "r")) {
            char line[512];
            while (std::fgets(line, sizeof line, t))
                if (!std::strncmp(line, "downloaded=", 11)) {
                    v.date = line + 11;
                    while (!v.date.empty() && (v.date.back() == '\n' || v.date.back() == '\r'))
                        v.date.pop_back();
                }
            std::fclose(t);
        }
        if (v.dlls > 0)
            found.push_back(v);
    }
    closedir(d);
    std::sort(found.begin(), found.end(), [](const InstalledVersion &a, const InstalledVersion &b) { return natural_less(b.name, a.name); });
    return found;
}

bool d3d_fetch_releases(D3dKind kind) {
    if (!start(std::string(d3d_source(kind).label) + "'s releases", "Asking GitHub"))
        return false;
    curl_start();
    std::thread(list_job, kind).detach();
    return true;
}

bool d3d_download(D3dKind kind, const Release &release) {
    if (!start(release.asset.substr(0, release.asset.find(".tar")), "Downloading"))
        return false;
    {
        std::lock_guard guard(lock);
        status.total = release.size;
    }
    curl_start();
    std::thread(download_job, kind, release).detach();
    return true;
}

bool d3d_download_files(const std::string &title, const std::string &folder, const std::vector<DownloadFile> &files,
                        const std::string &tag) {
    if (!start(title, "Starting"))
        return false;
    std::thread(files_job, folder, files, tag).detach();
    return true;
}

std::string file_sha256(const std::string &path) {
    FILE *f = std::fopen(path.c_str(), "rb");
    if (!f)
        return "";
    Sha256 sha;
    std::vector<unsigned char> buffer(1 << 20);
    size_t n;
    while ((n = std::fread(buffer.data(), 1, buffer.size(), f)) > 0)
        sha.add(buffer.data(), n);
    const bool bad = std::ferror(f);
    std::fclose(f);
    return bad ? "" : sha.hex();
}

D3dStatus d3d_status() {
    std::lock_guard guard(lock);
    return status;
}

void d3d_acknowledge() {
    std::lock_guard guard(lock);
    status.finished = false;
}

std::string d3d_delete(const std::string &name) {
    if (!plain_name(name))
        return "That is not a version's folder.";
    {
        std::lock_guard guard(lock);
        if (status.running)
            return "Wait for the download to end first.";
    }
    const std::string path = std::string(D3D_DIR) + "/" + name;
    if (!is_dir(path))
        return "";
    return remove_tree(path) ? "" : "Some of " + path + " could not be deleted.";
}

std::map<std::string, std::vector<std::string>> d3d_users() {
    std::map<std::string, std::vector<std::string>> users;
    for (const D3dSource &src : SOURCES)
        if (const char *v = getenv(src.env); v && *v)
            users[v].push_back("every program");
    DIR *d = opendir(PROFILES);
    if (!d)
        return users;
    while (const dirent *e = readdir(d)) {
        const std::string file = e->d_name;
        if (!ends_with(lower(file), ".ini"))
            continue;
        FILE *f = std::fopen((std::string(PROFILES) + "/" + file).c_str(), "r");
        if (!f)
            continue;
        char line[1024];
        while (std::fgets(line, sizeof line, f))
            for (const D3dSource &src : SOURCES) {
                const size_t n = std::strlen(src.env);
                if (std::strncmp(line, src.env, n) || line[n] != '=')
                    continue;
                std::string v = line + n + 1;
                while (!v.empty() && (v.back() == '\n' || v.back() == '\r' || v.back() == ' '))
                    v.pop_back();
                if (!v.empty())
                    users[v].push_back(file.substr(0, file.size() - 4));
            }
        std::fclose(f);
    }
    closedir(d);
    return users;
}

int pe_bits(const std::string &path) {
    FILE *f = std::fopen(path.c_str(), "rb");
    if (!f)
        return 0;
    unsigned char dos[64], pe[6];
    int bits = 0;
    if (std::fread(dos, 1, sizeof dos, f) == sizeof dos && dos[0] == 'M' && dos[1] == 'Z') {
        const long at = static_cast<long>(dos[0x3c] | (dos[0x3d] << 8) | (dos[0x3e] << 16) | (static_cast<unsigned int>(dos[0x3f]) << 24));
        if (at > 0 && at < (1 << 24) && !std::fseek(f, at, SEEK_SET) && std::fread(pe, 1, sizeof pe, f) == sizeof pe &&
            !std::memcmp(pe, "PE\0\0", 4)) {
            const unsigned int machine = pe[4] | (pe[5] << 8);
            bits = machine == 0x14c ? 32 : machine == 0x8664 ? 64 : 0;
        }
    }
    std::fclose(f);
    return bits;
}

namespace {

void scan_dlls(const std::string &dir, const std::string &rel, int depth, std::vector<UserDll> &out) {
    DIR *d = opendir(dir.c_str());
    if (!d)
        return;
    while (const dirent *e = readdir(d)) {
        const std::string name = e->d_name;
        if (name[0] == '.')
            continue;
        const std::string path = dir + "/" + name;
        if (is_dir(path)) {
            if (depth < 4)
                scan_dlls(path, rel.empty() ? name : rel + "/" + name, depth + 1, out);
            continue;
        }
        if (!ends_with(lower(name), ".dll"))
            continue;
        UserDll u;
        u.path = path, u.file = name, u.folder = rel;
        u.bits = pe_bits(path);
        u.bytes = std::max(0LL, file_size(path));
        out.push_back(u);
        if (out.size() >= 400)
            break;
    }
    closedir(d);
}

} // namespace

std::vector<UserDll> user_dlls() {
    if (!is_dir(USER_DLLS_DIR)) {
        mkdir(WINEPS4_DATA, 0777);
        if (!mkdir(USER_DLLS_DIR, 0777))
            if (FILE *f = std::fopen((std::string(USER_DLLS_DIR) + "/README.txt").c_str(), "w")) {
                std::fprintf(f, "Put Windows DLL files here, in folders or not (FTP, or Files from a USB stick).\n"
                                "A game's settings in WinePS4's Library (Game settings > Your DLLs) can use some of\n"
                                "them: each one is loaded in place of Windows' or Wine's own copy of a DLL of its\n"
                                "name, for that game only. A DLL next to the game's program still comes first.\n"
                                "32-bit and 64-bit copies of one DLL can both be used: each process takes its own.\n");
                std::fclose(f);
            }
    }
    std::vector<UserDll> found;
    scan_dlls(USER_DLLS_DIR, "", 0, found);
    std::sort(found.begin(), found.end(), [](const UserDll &a, const UserDll &b) {
        return lower(a.folder) != lower(b.folder) ? lower(a.folder) < lower(b.folder) : lower(a.file) < lower(b.file);
    });
    return found;
}

} // namespace shell
