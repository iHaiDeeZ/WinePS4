// (v01.65) Which picture on the internet is a game's (coverart.cpp asks): titles compared, the answers of Steam's
// store and of Wikipedia read. A wrong cover is worse than none, so a title has to be the same one, not a similar
// one. No system call here: tests/coverart.cpp runs it on a PC, on answers those servers gave.
#pragma once

#include <algorithm>
#include <cctype>
#include <cstring>
#include <string>
#include <vector>

#include "webdata.h"

namespace shell::art {

// A title in words: small letters and digits, no marks, "&" as "and", Roman numerals from II to XX as numbers
inline std::vector<std::string> title_words(const std::string &title) {
    std::vector<std::string> words;
    std::string word;
    const auto end_word = [&] {
        static const char *const roman[] = {"ii", "iii", "iv", "v", "vi", "vii", "viii", "ix", "x", "xi", "xii", "xiii",
                                            "xiv", "xv", "xvi", "xvii", "xviii", "xix", "xx"};
        if (word.empty())
            return;
        for (size_t i = 0; i < sizeof roman / sizeof *roman; i++)
            if (word == roman[i]) {
                word = std::to_string(i + 2);
                break;
            }
        words.push_back(word);
        word.clear();
    };
    for (size_t i = 0; i < title.size(); i++) {
        const unsigned char c = static_cast<unsigned char>(title[i]);
        if (c == '\'' || c == '`') {
            continue;  // (Marvel's: one word)
        } else if (c == 0xe2 && i + 2 < title.size() && static_cast<unsigned char>(title[i + 1]) == 0x80 &&
                   (static_cast<unsigned char>(title[i + 2]) == 0x99 || static_cast<unsigned char>(title[i + 2]) == 0x98)) {
            i += 2;  // (a curly apostrophe)
        } else if ((c == 0xc2 && i + 1 < title.size() && static_cast<unsigned char>(title[i + 1]) == 0xae) ||
                   (c == 0xe2 && i + 2 < title.size() && static_cast<unsigned char>(title[i + 1]) == 0x84)) {
            i += c == 0xc2 ? 1 : 2;  // (the registered and trademark signs: not a space, "Cry(R) 2" has one of its own)
        } else if (c == '&') {
            end_word();
            words.push_back("and");
        } else if (std::isalnum(c) || c >= 0x80) {
            word += static_cast<char>(c < 0x80 ? std::tolower(c) : c);
        } else {
            end_word();
        }
    }
    end_word();
    return words;
}

inline std::string joined(const std::vector<std::string> &words, const char *between = "") {
    std::string s;
    for (const std::string &w : words)
        s += (s.empty() ? "" : between) + w;
    return s;
}

// The words an edition's name adds: "Grand Theft Auto IV: The Complete Edition" has Grand Theft Auto IV's cover.
// (Not Remake, Remastered, HD, Definitive, Enhanced: those are other games with covers of their own.)
inline bool edition_words(const std::vector<std::string> &words, size_t from) {
    static const char *const known[] = {"the", "complete", "edition", "goty", "game", "of", "year",
                                        "special", "deluxe", "gold", "standard", "digital", "collectors", "directors", "cut",
                                        "anniversary", "legacy", "classic", "ultimate", "premium", "royal", "scholarship"};
    bool says_edition = false;
    for (size_t i = from; i < words.size(); i++) {
        if (std::none_of(std::begin(known), std::end(known), [&](const char *k) { return words[i] == k; }))
            return false;
        says_edition |= words[i] == "edition" || words[i] == "goty" || words[i] == "cut" || words[i] == "year";
    }
    return says_edition;
}

// Whether two titles name the same game: word for word, written together ("FarCry2"), or one with an edition's name
inline bool same_title(const std::string &a, const std::string &b) {
    std::vector<std::string> x = title_words(a), y = title_words(b);
    if (x.empty() || y.empty())
        return false;
    if (joined(x) == joined(y))
        return true;
    if (x.size() > y.size())
        x.swap(y);
    return std::equal(x.begin(), x.end(), y.begin()) && edition_words(y, x.size());
}

// What to search for: the title with its joined words taken apart ("FarCry2" as "Far Cry 2") when it is one word
inline std::string search_text(const std::string &title) {
    std::string clean;
    for (const char c : title)
        clean += c == '_' ? ' ' : c;
    if (clean.find(' ') != std::string::npos)
        return clean;
    std::string out;
    for (size_t i = 0; i < clean.size(); i++) {
        const auto kind = [&](size_t k) {
            const unsigned char c = static_cast<unsigned char>(clean[k]);
            return std::isdigit(c) ? 1 : std::isupper(c) ? 2 : std::isalpha(c) || c >= 0x80 ? 3 : 0;
        };
        if (i && ((kind(i) == 1 && kind(i - 1) != 1) || (kind(i) == 2 && kind(i - 1) == 3) ||
                  (kind(i) >= 2 && kind(i - 1) == 1)))
            out += ' ';
        out += clean[i];
    }
    return out;
}

// A title worth asking for: not a program's file name that says nothing ("game", "launcher"), nor two letters
inline bool worth_asking(const std::string &title) {
    const std::vector<std::string> w = title_words(title);
    const std::string all = joined(w);
    if (all.size() < 3)
        return false;
    static const char *const nothing[] = {"game", "launcher", "start", "play", "main", "client", "default", "app", "setup",
                                          "install", "run", "test", "win", "win32", "win64", "shipping", "new", "untitled"};
    return std::none_of(std::begin(nothing), std::end(nothing), [&](const char *n) { return all == n; });
}

inline std::string url_escape(const std::string &s) {
    static const char hex[] = "0123456789ABCDEF";
    std::string out;
    for (const char ch : s) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~')
            out += ch;
        else
            out += '%', out += hex[c >> 4], out += hex[c & 15];
    }
    return out;
}

// --- Steam -----------------------------------------------------------------------------------------------

inline std::string steam_search_url(const std::string &title) {
    return "https://store.steampowered.com/api/storesearch/?term=" + url_escape(search_text(title)) + "&l=english&cc=US";
}

// The number of the game of that title in the store's answer; "" when none is
inline std::string steam_search_pick(const std::string &json, const std::string &title) {
    Json v;
    if (!parse_json(json, v))
        return {};
    const Json *items = v.get("items");
    if (!items || items->type != Json::Array)
        return {};
    std::string near;
    for (const Json &it : items->a) {
        const Json *id = it.get("id");
        const std::string name = it.text("name");
        if (!id || id->type != Json::Number || id->n < 1 || id->n > 4294967295.0 || !same_title(name, title))
            continue;
        const std::string number = std::to_string(static_cast<unsigned long long>(id->n));
        if (joined(title_words(name)) == joined(title_words(title)))
            return number;  // (word for word: before an edition of it)
        if (near.empty())
            near = number;
    }
    return near;
}

inline std::string steam_assets_url(const std::string &appid) {
    return "https://api.steampowered.com/IStoreBrowseService/GetItems/v1/?input_json=" +
           url_escape("{\"ids\":[{\"appid\":" + appid + "}],\"context\":{\"language\":\"english\",\"country_code\":\"US\"},"
                      "\"data_request\":{\"include_assets\":true}}");
}

struct SteamArt {
    std::string cover;       // 2:3, as Steam's own library shows it ("" none)
    std::string banner;      // the store's wide picture, when it has no 2:3 one
    std::string background;  // the wide picture behind a game in Steam's library ("" none)
};

// The addresses of a game's pictures, in Steam's answer
inline SteamArt steam_assets_pick(const std::string &json) {
    SteamArt art;
    Json v;
    if (!parse_json(json, v))
        return art;
    const Json *r = v.get("response"), *items = r ? r->get("store_items") : nullptr;
    if (!items || items->type != Json::Array || items->a.empty())
        return art;
    const Json *assets = items->a[0].get("assets");
    if (!assets)
        return art;
    const std::string format = assets->text("asset_url_format");
    const size_t at = format.find("${FILENAME}");
    if (at == std::string::npos)
        return art;
    const auto address = [&](std::initializer_list<const char *> names) -> std::string {
        for (const char *name : names) {
            const std::string file = assets->text(name);
            // (a name within its own folder, not an address of another place)
            if (!file.empty() && file.find("..") == std::string::npos && file.find(':') == std::string::npos && file[0] != '/')
                return "https://shared.fastly.steamstatic.com/store_item_assets/" + format.substr(0, at) + file + format.substr(at + 11);
        }
        return {};
    };
    art.cover = address({"library_capsule_2x", "library_capsule"});
    art.banner = address({"main_capsule", "header"});
    art.background = address({"library_hero"});
    return art;
}

// --- Wikipedia: the box of a game Steam doesn't sell --------------------------------------------------------

inline std::string wiki_search_url(const std::string &title) {
    return "https://en.wikipedia.org/w/api.php?action=query&format=json&generator=search&gsrlimit=8&prop=pageimages%7Cdescription"
           "&piprop=thumbnail&pithumbsize=600&pilicense=any&gsrsearch=" + url_escape(search_text(title) + " video game");
}

// The picture of the page that is about the video game of that title; "" when none is
inline std::string wiki_pick(const std::string &json, const std::string &title) {
    Json v;
    if (!parse_json(json, v))
        return {};
    const Json *q = v.get("query"), *pages = q ? q->get("pages") : nullptr;
    if (!pages || pages->type != Json::Object)
        return {};
    std::string best;
    double best_index = 1e9;
    for (const auto &[id, page] : pages->o) {
        std::string about = page.text("description"), name = page.text("title");
        std::transform(about.begin(), about.end(), about.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        // ("2005 video game", "2008 first-person shooter video game"; not a series, a film or a character)
        const size_t game = about.find("video game");
        if (game == std::string::npos || about.find("series") != std::string::npos || about.find("franchise") != std::string::npos ||
            about.find("character") != std::string::npos || about.find("soundtrack") != std::string::npos)
            continue;
        const size_t paren = name.rfind(" (");
        if (paren != std::string::npos && !name.empty() && name.back() == ')')
            name.resize(paren);  // (Ultimate Spider-Man (video game))
        if (!same_title(name, title))
            continue;
        const Json *thumb = page.get("thumbnail"), *index = page.get("index");
        const std::string source = thumb ? thumb->text("source") : std::string();
        if (source.rfind("https://upload.wikimedia.org/", 0) != 0)
            continue;
        const double at = index && index->type == Json::Number ? index->n : 1e8;
        if (at < best_index)
            best = source, best_index = at;
    }
    return best;
}

// --- files -----------------------------------------------------------------------------------------------

// The name a found picture is kept under: Steam's number, or the title's words
inline std::string file_stem(const std::string &appid, const std::string &title) {
    if (!appid.empty())
        return "steam-" + appid;
    std::string s = joined(title_words(title), "-");
    if (s.size() > 80) {  // (cut between characters)
        size_t n = 80;
        while (n && (static_cast<unsigned char>(s[n]) & 0xc0) == 0x80)
            n--;
        s.resize(n);
    }
    return "title-" + s;
}

// What a downloaded picture is by its first bytes: its name's ending, "" when it's none (an error page)
inline const char *picture_ending(const std::string &data) {
    const auto starts = [&](const char *bytes, size_t n) { return data.size() > 64 && !std::memcmp(data.data(), bytes, n); };
    if (starts("\xff\xd8\xff", 3))
        return ".jpg";
    if (starts("\x89PNG\r\n\x1a\n", 8))
        return ".png";
    if (starts("RIFF", 4) && !std::memcmp(data.data() + 8, "WEBP", 4))
        return ".webp";
    return "";
}

} // namespace shell::art
