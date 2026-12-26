// WinePS4's updates (v01.58), what is decided without the network or the disk: which of GitHub's releases is newer
// and right to take, what to do with a part of a file, when to try again, and the card's words. No system call
// here: tests/updates.cpp runs all of it on any PC. The thread that does the work: updates.cpp.
#pragma once

#include <array>
#include <map>
#include <optional>

#include "webdata.h"

namespace shell {

// --- Versions ------------------------------------------------------------------------------------------

using Version = std::array<uint32_t, 4>;  // 01.58: {1, 58, 0, 0}

// "01.58" or "v01.58": one to four numbers with dots between; nothing else ("v2-beta", "1..2") is a version
inline std::optional<Version> parse_version(const std::string &text) {
    Version v{};
    size_t at = !text.empty() && text[0] == 'v' ? 1 : 0, part = 0;
    for (;; part++, at++) {
        const size_t start = at;
        while (at < text.size() && text[at] >= '0' && text[at] <= '9')
            at++;
        if (part >= v.size() || at == start || at - start > 9)
            return std::nullopt;
        v[part] = static_cast<uint32_t>(std::strtoul(text.substr(start, at - start).c_str(), nullptr, 10));
        if (at == text.size())
            return v;
        if (text[at] != '.')
            return std::nullopt;
    }
}

// (a build with no version of its own, "00.00": never updated by itself)
inline bool version_is_none(const std::string &text) {
    const auto v = parse_version(text);
    return !v || *v == Version{};
}

// --- The release's text --------------------------------------------------------------------------------

// One line without Markdown, HTML, control characters and characters that turn the text's direction; bytes
// that are no UTF-8 are left out
inline std::string clean_line(const std::string &line) {
    // links and pictures: [text](address) is its text, ![text](address) nothing
    std::string s;
    for (size_t i = 0; i < line.size();) {
        const bool picture = line[i] == '!' && i + 1 < line.size() && line[i + 1] == '[';
        if (line[i] == '[' || picture) {
            const size_t open = i + picture, close = line.find("](", open);
            const size_t end = close == std::string::npos ? close : line.find(')', close);
            if (end != std::string::npos) {
                if (!picture)
                    s += line.substr(open + 1, close - open - 1);
                i = end + 1;
                continue;
            }
        }
        if (line[i] == '<' && i + 1 < line.size() && (std::isalpha(static_cast<unsigned char>(line[i + 1])) || line[i + 1] == '/' || line[i + 1] == '!')) {
            const size_t end = line.find('>', i);
            if (end != std::string::npos) {
                i = end + 1;
                continue;
            }
        }
        s += line[i++];
    }
    static const std::pair<const char *, const char *> entities[] = {
        {"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&#39;", "'"}, {"&nbsp;", " "}, {"&amp;", "&"}};
    for (const auto &[from, to] : entities)
        for (size_t at = 0; (at = s.find(from, at)) != std::string::npos; at++)
            s.replace(at, std::strlen(from), to);
    // what starts the line: headings, quotes, lists
    size_t at = 0;
    const auto spaces = [&] {
        while (at < s.size() && (s[at] == ' ' || s[at] == '\t'))
            at++;
    };
    spaces();
    while (at < s.size() && (s[at] == '#' || s[at] == '>')) {
        at++;
        spaces();
    }
    if (at + 1 < s.size() && (s[at] == '-' || s[at] == '*' || s[at] == '+') && s[at + 1] == ' ') {
        at++;
        spaces();
        if (s.compare(at, 4, "[ ] ") == 0 || s.compare(at, 4, "[x] ") == 0)
            at += 4;
    }
    s.erase(0, at);
    const auto word = [&](size_t i) { return i < s.size() && (std::isalnum(static_cast<unsigned char>(s[i])) || (s[i] & 0x80)); };
    std::string out;
    for (size_t i = 0; i < s.size();) {
        const unsigned char ch = static_cast<unsigned char>(s[i]);
        if (ch < 0x80) {
            // the run of this character: [first, end)
            size_t first = i, end = i;
            while (first > 0 && s[first - 1] == s[i])
                first--;
            while (end < s.size() && s[end] == s[i])
                end++;
            const bool in_word = first > 0 && word(first - 1) && word(end);
            const bool alone = first > 0 && s[first - 1] == ' ' && end < s.size() && s[end] == ' ';
            i++;
            if (ch == '`' || (ch == '~' && end - first > 1) || (ch == '*' && !alone) || (ch == '_' && !in_word))
                continue;  // (but 2 * 3, and WINEPS4_DATA)
            if (ch < 0x20 || ch == 0x7f) {
                if (ch == '\t')
                    out += ' ';
                continue;
            }
            out += static_cast<char>(ch);
            continue;
        }
        const int n = ch >= 0xf0 && ch <= 0xf4 ? 4 : ch >= 0xe0 && ch < 0xf0 ? 3 : ch >= 0xc2 && ch < 0xe0 ? 2 : 0;
        uint32_t c = n == 4 ? ch & 7u : n == 3 ? ch & 15u : ch & 31u;
        bool good = n > 0 && i + n <= s.size();
        for (int k = 1; good && k < n; k++) {
            const unsigned char next = static_cast<unsigned char>(s[i + k]);
            good = (next & 0xc0) == 0x80;
            c = c << 6 | (next & 0x3fu);
        }
        good = good && !(n == 3 && c < 0x800) && !(n == 4 && (c < 0x10000 || c > 0x10ffff)) && !(c >= 0xd800 && c < 0xe000);
        if (!good) {
            i++;
            continue;
        }
        const bool hidden = c < 0xa0 || c == 0xad || c == 0x61c || (c >= 0x200b && c <= 0x200f) || (c >= 0x2028 && c <= 0x202e) ||
                            (c >= 0x2060 && c <= 0x206f) || (c >= 0xfe00 && c <= 0xfe0f) || c == 0xfeff || c == 0xfffd || c >= 0xe0000;
        if (c == 0xa0)
            out += ' ';
        else if (!hidden)
            out.append(s, i, static_cast<size_t>(n));
        i += static_cast<size_t>(n);
    }
    // spaces: one at a time, none at the ends
    std::string tidy;
    for (char ch : out)
        if (ch != ' ' || (!tidy.empty() && tidy.back() != ' '))
            tidy += ch;
    while (!tidy.empty() && tidy.back() == ' ')
        tidy.pop_back();
    return tidy;
}

// The first lines of a release's text that say something, each at most `length` characters
inline std::vector<std::string> clean_notes(const std::string &body, size_t lines, size_t length = 200) {
    std::vector<std::string> notes;
    const std::string text = body.substr(0, 16384);
    bool code = false;
    for (size_t at = 0; at < text.size() && notes.size() < lines;) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos)
            end = text.size();
        const std::string raw = text.substr(at, end - at);
        at = end + 1;
        const size_t first = raw.find_first_not_of(" \t\r");
        if (first == std::string::npos)
            continue;
        if (raw.compare(first, 3, "```") == 0 || raw.compare(first, 3, "~~~") == 0) {
            code = !code;
            continue;
        }
        if (code || raw[first] == '#')  // (headings: "What's new" says nothing by itself)
            continue;
        std::string line = clean_line(raw);
        if (std::none_of(line.begin(), line.end(), [](char ch) { return std::isalnum(static_cast<unsigned char>(ch)) || (ch & 0x80); }))
            continue;  // (---, |---|)
        size_t characters = 0, cut = 0;
        while (cut < line.size() && characters < length) {
            cut++;
            while (cut < line.size() && (line[cut] & 0xc0) == 0x80)
                cut++;
            characters++;
        }
        if (cut < line.size())
            line = line.substr(0, cut) + "...";
        notes.push_back(line);
    }
    return notes;
}

// --- GitHub's releases --------------------------------------------------------------------------------

struct UpdateRules {
    std::string downloads = "https://github.com/iHaiDeeZ/WinePS4/releases/download/";  // where a package's address starts
    long long least = 64LL << 20, most = 16LL << 30;                                   // a package's bytes
};

struct UpdateRelease {
    std::string version;   // 01.59, as its tag has it ("": none)
    std::string url, sha256;
    long long size = 0;
    std::vector<std::string> notes;
    std::string problem;   // why it can't be downloaded; "": it can
};

inline std::string update_file(const std::string &version) { return "WinePS4-v" + version + ".pkg"; }

// A name this app gives a package on its way (and no other): WinePS4-v01.59.pkg.part
inline bool update_part_name(const std::string &name) {
    const std::string start = "WinePS4-v", end = ".pkg.part";
    if (name.size() <= start.size() + end.size() || name.compare(0, start.size(), start) || name.compare(name.size() - end.size(), end.size(), end))
        return false;
    const std::string version = name.substr(start.size(), name.size() - start.size() - end.size());
    return version[0] != 'v' && parse_version(version).has_value();
}

inline bool is_sha256(const std::string &text) {
    return text.size() == 64 && std::all_of(text.begin(), text.end(), [](char ch) { return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'); });
}

// Why a release's package can't be taken ("": it can): also asked of what updates.txt kept
inline std::string update_problem(const UpdateRelease &r, const UpdateRules &rules) {
    const std::string file = update_file(r.version);
    if (r.version.empty() || r.version[0] == 'v' || !parse_version(r.version))
        return "Its version could not be read.";
    const std::string &u = r.url;
    const bool plain = std::all_of(u.begin(), u.end(), [](char ch) {
        return std::isalnum(static_cast<unsigned char>(ch)) || std::strchr("-._~:/", ch);
    });
    if (u.rfind(rules.downloads, 0) != 0 || !plain || u.find("..") != std::string::npos ||
        u.size() < rules.downloads.size() + file.size() + 1 || u.compare(u.size() - file.size() - 1, file.size() + 1, "/" + file))
        return file + "'s address isn't one of WinePS4's releases on GitHub.";
    if (r.size < rules.least || r.size > rules.most)
        return file + " has a size that can't be right (" + std::to_string(r.size) + " bytes).";
    if (!is_sha256(r.sha256))
        return "GitHub gives no SHA-256 checksum for " + file + ", so it could not be checked.";
    return "";
}

struct UpdatePick {
    std::string error;      // the answer could not be read
    bool newer = false;     // a published release has a higher version than the one running
    UpdateRelease release;  // the highest one
};

// The highest published release above `running` in GitHub's list, and its package
inline UpdatePick pick_update(const std::string &answer, const std::string &running, const UpdateRules &rules = {}) {
    UpdatePick pick;
    Json root;
    if (!parse_json(answer, root) || root.type != Json::Array) {
        pick.error = "GitHub's answer could not be read.";
        return pick;
    }
    const auto is_false = [](const Json *v) { return v && v->type == Json::Bool && !v->b; };
    Version best = parse_version(running).value_or(Version{});
    const Json *found = nullptr;
    for (const Json &r : root.a) {
        if (r.type != Json::Object || !is_false(r.get("draft")) || !is_false(r.get("prerelease")) || r.text("published_at").empty())
            continue;
        const auto version = parse_version(r.text("tag_name"));
        if (version && *version > best)
            best = *version, found = &r;
    }
    if (!found)
        return pick;
    pick.newer = true;
    UpdateRelease &release = pick.release;
    const std::string tag = found->text("tag_name");
    release.version = tag[0] == 'v' ? tag.substr(1) : tag;
    release.notes = clean_notes(found->text("body"), 2);
    // (the name must be this one exactly: a package of another kind, should there ever be one, is never taken)
    const std::string file = update_file(release.version);
    const Json *asset = nullptr, *assets = found->get("assets");
    if (assets && assets->type == Json::Array)
        for (const Json &a : assets->a)
            if (a.type == Json::Object && a.text("name") == file) {
                asset = &a;
                break;
            }
    if (!asset) {
        release.problem = "The release has no file named " + file + ".";
        return pick;
    }
    if (asset->text("state") != "uploaded") {
        release.problem = file + " isn't on GitHub whole yet: try again later.";
        return pick;
    }
    release.url = asset->text("browser_download_url");
    const Json *size = asset->get("size");
    if (size && size->type == Json::Number && size->n >= 1 && size->n <= 9e15)
        release.size = static_cast<long long>(size->n);
    if (size && size->type == Json::Number && static_cast<double>(release.size) != size->n)
        release.size = 0;  // (not a whole number)
    std::string digest = asset->text("digest");
    if (digest.rfind("sha256:", 0) == 0) {
        release.sha256 = digest.substr(7);
        for (char &ch : release.sha256)
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    release.problem = update_problem(release, rules);
    return pick;
}

// --- When, and how to go on ---------------------------------------------------------------------------

constexpr long long UPDATE_EVERY = 6 * 3600;  // between two checks of its own

// Whether a check is due: 6 hours after the last (0: none yet), or when the clock now stands before it
inline bool check_due(long long now, long long last, long long every = UPDATE_EVERY) {
    return last <= 0 || now < last || now - last >= every;
}

// The pause before a download's try after `failures` failed ones in a row, in seconds; -1: no more
inline int retry_pause(int failures) {
    static const int pauses[] = {0, 5, 15, 30, 60, 120, 300, 600, 900, 1800, 1800};
    return failures < 0 ? 0 : failures < static_cast<int>(std::size(pauses)) ? pauses[failures] : -1;
}
// ... and before an own check's try while GitHub can't be reached: for as long as the app runs, but seldom
inline int recheck_pause(int failures) {
    static const int pauses[] = {0, 30, 60, 120, 300, 900, 1800};
    return pauses[std::clamp(failures, 0, static_cast<int>(std::size(pauses)) - 1)];
}

// What is missing for the rest of a file and `reserve` bytes to stay free; 0: enough
inline long long space_missing(long long free, long long size, long long have, long long reserve) {
    return std::max(0LL, size - have + reserve - free);
}

enum class PartPlan { Fresh, Continue, Whole };

// A part on the disk (-1: none), whose release's checksum was noted as `noted`, for the release wanted
inline PartPlan plan_part(long long on_disk, const std::string &noted, const std::string &wanted, long long size) {
    if (on_disk <= 0 || noted != wanted || on_disk > size)
        return PartPlan::Fresh;
    return on_disk == size ? PartPlan::Whole : PartPlan::Continue;
}

enum class AnswerPlan { Append, Restart, Refuse };

// A server's answer to a request for the file from byte `from` on: its bytes go after the part, take its place,
// or are another file's
inline AnswerPlan plan_answer(long code, const std::string &content_range, long long length, long long from, long long size) {
    if (code == 206) {
        long long a = -1, b = -1, total = -1;
        char star = 0;
        const int n = std::sscanf(content_range.c_str(), "bytes %lld-%lld/%lld", &a, &b, &total);
        if (n == 2 && std::sscanf(content_range.c_str(), "bytes %*[0-9]-%*[0-9]/%c", &star) == 1 && star == '*')
            total = size;
        return a == from && b == size - 1 && total == size ? AnswerPlan::Append : AnswerPlan::Refuse;
    }
    if (code != 200 || (length >= 0 && length != size))
        return AnswerPlan::Refuse;
    return from > 0 ? AnswerPlan::Restart : AnswerPlan::Append;
}

// --- updates.txt: key=value lines -----------------------------------------------------------------------

using UpdateNotes = std::map<std::string, std::string>;

inline UpdateNotes read_update_notes(const std::string &text) {
    UpdateNotes notes;
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos)
            end = text.size();
        std::string line = text.substr(at, end - at);
        at = end + 1;
        while (!line.empty() && line.back() == '\r')
            line.pop_back();
        const size_t equal = line.find('=');
        if (line[0] != '#' && equal != std::string::npos && equal > 0)
            notes[line.substr(0, equal)] = line.substr(equal + 1);
    }
    return notes;
}

inline std::string write_update_notes(const UpdateNotes &notes) {
    std::string text = "# WinePS4's updates (Settings > System > Updates): what it knows of the newest release\n";
    for (const auto &[key, value] : notes)
        if (!value.empty() && value.find_first_of("\r\n") == std::string::npos)
            text += key + "=" + value + "\n";
    return text;
}

// --- The card's words ---------------------------------------------------------------------------------

enum class UpdateStep {
    Nothing,      // no newer release is known
    Found,        // one is, and nothing is on its way
    Waiting,      // for the program that runs to end
    Looking,      // the file, or the part of it, already on the disk is read
    Downloading,
    Again,        // the next try comes in retry_in seconds
    Stopped,      // by the user
    Ready,        // the package is in /data/pkg
    Failed,       // error says why
};

struct UpdateStatus {
    UpdateStep step = UpdateStep::Nothing;
    bool checking = false;
    bool program_runs = false;  // (Waiting: for it, or else the few seconds after one ended)
    long long checked = 0;   // when GitHub last answered; 0: never
    std::string version;     // the newer release's
    std::vector<std::string> notes;
    long long done = 0, total = 0;  // bytes
    int retry_in = 0;
    std::string error;       // of the check or the download
    bool can_download = false, can_stop = false;
    bool operator==(const UpdateStatus &) const = default;
};

inline std::string update_size(long long bytes) {
    char text[32];
    if (bytes >= 1LL << 30)
        std::snprintf(text, sizeof text, "%.1f GB", static_cast<double>(bytes) / (1 << 30));
    else
        std::snprintf(text, sizeof text, "%lld MB", (bytes + (1 << 20) - 1) >> 20);
    return text;
}

// The card's line; `clock`: when GitHub last answered, as the desktop writes times
inline std::string update_text(const UpdateStatus &s, const std::string &running, const std::string &clock) {
    const std::string own = "WinePS4 v" + running, out = "v" + s.version + " is out";
    const int percent = s.total > 0 ? static_cast<int>(s.done * 100 / s.total) : 0;
    const std::string part = std::to_string(percent) + "% of " + update_size(s.total);
    if (s.checking)
        return own + ": asking GitHub for a newer version...";
    switch (s.step) {
    case UpdateStep::Nothing: break;
    case UpdateStep::Found: return own + ": " + out + (s.total > 0 ? " (" + update_size(s.total) + ")" : std::string());
    case UpdateStep::Waiting: return own + ": " + out + ", " + (s.done > 0 ? part + " here: " : std::string()) + (s.program_runs ? "waiting while a program runs" : "going on in a moment");
    case UpdateStep::Looking: return own + ": " + out + ", checking what is in /data/pkg, " + part;
    case UpdateStep::Downloading: return own + ": " + out + ", downloading " + part;
    case UpdateStep::Again:
        return own + ": " + out + ", " + part + " here: trying again " +
               (s.retry_in >= 90 ? "in " + std::to_string((s.retry_in + 59) / 60) + " minutes" : s.retry_in > 0 ? "in " + std::to_string(s.retry_in) + " s" : "now");
    case UpdateStep::Stopped: return own + ": " + out + ", its download was stopped" + (s.done > 0 ? " at " + part : std::string());
    case UpdateStep::Ready: return own + ": v" + s.version + " is in /data/pkg. Close WinePS4 and install it with GoldHEN's Package Installer";
    case UpdateStep::Failed: return own + ": " + out + ", not downloaded";
    }
    if (!s.error.empty())
        return own + ": the last check failed";
    return own + (s.checked > 0 ? ": up to date as of " + clock : std::string(": not checked yet"));
}

} // namespace shell
