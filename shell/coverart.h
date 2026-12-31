// (v01.65) The Library's pictures from the internet: a cover and a background for each game that has none on the
// console. Steam's store by a game's number, or by its title for one that isn't Steam's; Wikipedia's picture of the box
// for a game Steam doesn't sell (artmatch.h says which answers count). They are kept in /data/WinePS4/covers/auto, a
// game nothing was found for is asked for again after two weeks. A thread of its own, which rests while a program runs.
// Off: the Library's menu, or WINEPS4_LIBRARY_ONLINE=0.
#pragma once

#include <string>
#include <vector>

namespace shell {

struct ArtWanted {
    std::string appid, title;  // a Steam game's number (else ""), its title
    bool cover = true;         // false: it has one here, only a background is looked for
};

// What was found for a game before: a file's path, "" none
std::string art_cover(const std::string &appid, const std::string &title);
std::string art_background(const std::string &appid, const std::string &title);

// The games to look for, in this order (in place of the ones given before)
void art_want(std::vector<ArtWanted> list);
// Once a turn of the desktop's loop: whether it may ask, and whether a program runs (it waits)
void art_turn(bool online, bool program_runs);
// A picture came since the last call
bool art_arrived();

} // namespace shell
