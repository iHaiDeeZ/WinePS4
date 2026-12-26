// (v01.58) A program chosen again before its window is there: Windows takes a while to start (a minute and a half after
// an update) and a big game half a minute, and each press of Cross used to start one more copy of it. No desktop in
// here: tests/startonce.cpp runs it on a PC.
#pragma once
#include <algorithm>
#include <map>
#include <string>
#include <vector>

namespace startonce {

using Args = std::vector<std::string>;

// A program to start once Windows is up. False: it waits there already, and starts once.
inline bool queue(std::vector<Args> &waiting, const Args &args) {
    if (std::find(waiting.begin(), waiting.end(), args) != waiting.end())
        return false;
    waiting.push_back(args);
    return true;
}

// The Library's tile pressed again: is what it started still on its way? following: the Library waits for its window
// (three minutes at most), seen: one has come; running: the programs the desktop started that haven't ended.
inline bool coming(bool same_tile, bool following, bool seen, const std::map<int, std::string> &running, const std::string &name) {
    return same_tile && following && !seen &&
           std::any_of(running.begin(), running.end(), [&](const auto &p) { return p.second == name; });
}

}  // namespace startonce
