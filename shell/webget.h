// The desktop's HTTPS (v01.58: from d3dversions.cpp, shared with the updates): libcurl, the server's certificate
// checked against the package's list. One call, one request: it returns when the answer is there.
#pragma once

#include <functional>
#include <string>

namespace shell {

// An answer's first lines, before its body
struct WebHead {
    long code = 0;              // HTTP's (200, 206, ...)
    long long length = -1;      // Content-Length; -1: not said
    std::string content_range;  // "bytes 100-199/200"; "": none
};

struct WebRequest {
    std::string url;
    bool api = false;           // GitHub's API: its headers, and what a refusal means
    bool plain = false;         // the file as it is: no compression on the way (a Range is of the file's own bytes)
    bool https_only = false;    // redirects too
    long long from = 0;         // more than 0: the file from this byte on (a server may send all of it: see begin)
    long seconds = 0;           // at most this long for all of it; 0: as long as data comes
    std::string *text = nullptr;                          // where the body goes (16 MiB at most) ...
    std::function<bool(const char *, size_t)> write;      // ... or this, a piece at a time; false: it can't be written
    std::function<bool(const WebHead &)> begin;           // before the body's first piece; false: stop
    std::function<bool(long long total, long long now)> progress;  // about once a second and with each piece; false: stop
};

struct WebAnswer {
    std::string error;          // what went wrong, "" when all of it came
    long code = 0;              // HTTP's; 0: no server answered
    bool stopped = false;       // begin or progress said stop
    bool certificate = false;   // the server's certificate was refused
};

// The library, started once (any thread; web_get does it too)
void web_start();
WebAnswer web_get(const WebRequest &request);

} // namespace shell
