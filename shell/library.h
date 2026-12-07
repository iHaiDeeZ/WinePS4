// WinePS4's Library (v01.19): the user's Windows games and programs as a grid of covers, an option
// next to the desktop. Where its list comes from (installed Steam games, programs run before, ones
// added by hand), what the user changed (library.txt), and the covers, decoded on a thread of their
// own and kept as small pictures. The view itself is the desktop's (desktop.cpp).
#pragma once

#include <string>
#include <vector>

#include "ps4_canvas.h"

namespace shell {

struct LibraryItem {
    std::string key;         // "steam:<appid>", or the program's path (the console's)
    std::string title;       // as shown (the user's own name for it, if they gave one)
    std::string path;        // a program: its file (.exe, .lnk, .bat); a Steam game: "" (Steam starts it)
    std::string appid;       // a Steam game's
    std::string folder;      // where its files are (Open file location)
    std::string icon;        // a file whose icon stands for it when it has no cover ("" none)
    std::string cover;       // its cover picture ("" none)
    long long cover_time = 0;// the picture's time (a new one put there is read again)
    bool cover_wide = false; // the cover is a wide banner (Steam's header.jpg), not a 2:3 one
    std::string detail;      // under its title: "Steam", the program's file name
    long long played = 0;    // when it was last started (Unix time), 0 never
    std::string manifest;    // a Steam game's app manifest (appmanifest_<appid>.acf), the console's path
};

// A Windows path (C:\...) as the console's file, its names' case as on the disk (desktop.cpp's)
using PathResolver = std::string (*)(const std::string &);

// The list, most recently played first: installed Steam games (their app manifests), programs run
// before (recent.txt, kept in library.txt once seen) and ones added by hand, without the ones the
// user removed. Reads a few small files; the PE titles it reads are kept.
std::vector<LibraryItem> library_scan(PathResolver resolve);

// The user's changes, kept in /data/WinePS4/library.txt
void library_add(const std::string &path);  // a program added by hand (shown again if it was removed)
void library_remove(const std::string &key);
void library_unhide_all();
int library_hidden_count();
void library_rename(const std::string &key, const std::string &title);  // "" goes back to its own name
void library_played(const std::string &key);                           // started now
// (v01.23) A Steam game's choices on its settings page: "start" ("nosteam": Cross starts it without
// Steam) and "exe" (the program Start without Steam runs, a console path; "" Steam's launch option)
std::string library_choice(const std::string &what, const std::string &key);
void library_choose(const std::string &what, const std::string &key, const std::string &value);
// Whether a program file can go into the Library (by its name: .exe, .lnk, .bat, .cmd, .com)
bool library_accepts(const std::string &path);

// Where it looks for a cover the user gives: /data/WinePS4/covers
extern const char *const LIBRARY_COVERS;

// The item's cover as a width x height picture (rounded corners in its alpha, not premultiplied), made
// on the cover thread the first time it's asked for: nullptr until then, or when it has none or it
// can't be read (the view draws its icon on a coloured tile instead). Kept until library_covers_trim.
const ps4ui::Image *library_cover(const LibraryItem &item, int width, int height, ps4ui::Color *tint = nullptr);
// A cover came since the last call (the view draws again)
bool library_covers_changed();
// Drops the covers not among these keys' (the view's items)
void library_covers_trim(const std::vector<LibraryItem> &keep);

} // namespace shell
