// The desktop's HTTPS: see webget.h.
#include "webget.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

#include <arpa/inet.h>
#include <curl/curl.h>
#include <strings.h>

#ifndef WINEPS4_CA_FILE
#define WINEPS4_CA_FILE "/app0/wine/share/ca-certificates.crt"  // (app/package.sh: Wine's TLS uses it too)
#endif

// ps4-kit's ps4_net.cpp
extern "C" int ps4_net_why(const char *name, char *text, size_t size);
extern "C" int ps4_net_resolve_at(const char *name, const uint32_t *servers, int count, char *text, size_t size, char *why,
                                  size_t why_size);

namespace shell {

namespace {

const char *const CA_FILE = WINEPS4_CA_FILE;

struct Transfer {
    const WebRequest &request;
    CURL *easy;
    WebHead head;
    bool begun = false, stopped = false;
};

bool begin(Transfer &t) {
    if (t.begun)
        return true;
    t.begun = true;
    curl_easy_getinfo(t.easy, CURLINFO_RESPONSE_CODE, &t.head.code);
    curl_off_t length = -1;
    curl_easy_getinfo(t.easy, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &length);
    t.head.length = length;
    t.stopped = t.request.begin && !t.request.begin(t.head);
    return !t.stopped;
}

size_t on_data(char *data, size_t size, size_t n, void *user) {
    auto &t = *static_cast<Transfer *>(user);
    if (!begin(t))
        return 0;
    if (t.request.text) {
        if (t.request.text->size() > (16u << 20))  // (GitHub's list is well under that)
            return 0;
        t.request.text->append(data, size * n);
        return size * n;
    }
    return !t.request.write || t.request.write(data, size * n) ? size * n : 0;
}

size_t on_header(char *data, size_t size, size_t n, void *user) {
    auto &t = *static_cast<Transfer *>(user);
    const std::string line(data, size * n);
    if (line.rfind("HTTP/", 0) == 0) {  // (after a redirect: another answer's)
        t.head.content_range.clear();
    } else if (!strncasecmp(line.c_str(), "Content-Range:", 14)) {
        const size_t first = line.find_first_not_of(" \t", 14), last = line.find_last_not_of(" \t\r\n");
        if (first != std::string::npos && last != std::string::npos && last >= first)
            t.head.content_range = line.substr(first, last - first + 1);
    }
    return size * n;
}

int on_progress(void *user, curl_off_t total, curl_off_t now, curl_off_t, curl_off_t) {
    auto &t = *static_cast<Transfer *>(user);
    if (t.request.progress && !t.request.progress(total, now))
        t.stopped = true;
    return t.stopped;
}

// The host wasn't found, or its lookup took all of the time to connect (curl's text says so: its times are of all the
// redirects together)
bool lost_host(CURLcode r, const char *error) {
    return r == CURLE_COULDNT_RESOLVE_HOST || (r == CURLE_OPERATION_TIMEDOUT && !std::strncmp(error, "Resolving timed out", 19));
}

// The host and port the transfer was at (after redirects: the last one's)
bool host_of(CURL *easy, std::string &host, std::string &port) {
    char *url = nullptr, *h = nullptr, *p = nullptr;
    curl_easy_getinfo(easy, CURLINFO_EFFECTIVE_URL, &url);
    CURLU *parts = curl_url();
    if (parts && url && !curl_url_set(parts, CURLUPART_URL, url, 0) && !curl_url_get(parts, CURLUPART_HOST, &h, 0) &&
        !curl_url_get(parts, CURLUPART_PORT, &p, CURLU_DEFAULT_PORT))
        host = h, port = p;
    curl_free(h);
    curl_free(p);
    curl_url_cleanup(parts);
    return !host.empty();
}

// A host the console's own DNS doesn't find is asked for at two public servers: only for what the desktop itself gets
// (GitHub, the components' makers), never for a program's names. The certificate check is as ever, so a wrong address
// gives an error and no wrong file. WINEPS4_PUBLIC_DNS=0: not asked.
std::string public_address(const std::string &host, std::string &why) {
    const char *set = std::getenv("WINEPS4_PUBLIC_DNS");
    if (set && !std::strcmp(set, "0"))
        return "";
    const uint32_t servers[] = {inet_addr("1.1.1.1"), inet_addr("8.8.8.8")};
    char address[64] = "", reason[200] = "";
    if (ps4_net_resolve_at(host.c_str(), servers, 2, address, sizeof address, reason, sizeof reason))
        return address;
    why += std::string(why.empty() ? "" : "; ") + "public DNS: " + reason;
    return "";
}

} // namespace

void web_start() {
    static std::once_flag once;
    std::call_once(once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

WebAnswer web_get(const WebRequest &request) {
    WebAnswer answer;
    web_start();
    CURL *easy = curl_easy_init();
    if (!easy) {
        answer.error = "The network library could not start.";
        return answer;
    }
    Transfer t{request, easy, {}};
    char error[CURL_ERROR_SIZE] = "";
    struct curl_slist *headers = nullptr;
    if (request.api) {
        headers = curl_slist_append(headers, "Accept: application/vnd.github+json");
        headers = curl_slist_append(headers, "X-GitHub-Api-Version: 2022-11-28");
    }
    curl_easy_setopt(easy, CURLOPT_URL, request.url.c_str());
    curl_easy_setopt(easy, CURLOPT_ERRORBUFFER, error);
    curl_easy_setopt(easy, CURLOPT_USERAGENT, "WinePS4 (https://github.com/iHaiDeeZ/WinePS4)");
    curl_easy_setopt(easy, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(easy, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(easy, CURLOPT_MAXREDIRS, 8L);
    curl_easy_setopt(easy, CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(easy, CURLOPT_CONNECTTIMEOUT, 20L);
    curl_easy_setopt(easy, CURLOPT_LOW_SPEED_LIMIT, 512L);  // (stalled a minute: given up)
    curl_easy_setopt(easy, CURLOPT_LOW_SPEED_TIME, 60L);
    if (request.seconds > 0)
        curl_easy_setopt(easy, CURLOPT_TIMEOUT, request.seconds);
    curl_easy_setopt(easy, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(easy, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(easy, CURLOPT_CAINFO, CA_FILE);
    if (!request.plain)
        curl_easy_setopt(easy, CURLOPT_ACCEPT_ENCODING, "");
    if (request.https_only) {
#if LIBCURL_VERSION_NUM >= 0x075500
        curl_easy_setopt(easy, CURLOPT_PROTOCOLS_STR, "https");
        curl_easy_setopt(easy, CURLOPT_REDIR_PROTOCOLS_STR, "https");
#else
        curl_easy_setopt(easy, CURLOPT_PROTOCOLS, static_cast<long>(CURLPROTO_HTTPS));
        curl_easy_setopt(easy, CURLOPT_REDIR_PROTOCOLS, static_cast<long>(CURLPROTO_HTTPS));
#endif
    }
    // (CURLOPT_RANGE, not RESUME_FROM: with that one curl refuses the whole file from a server without ranges)
    const std::string range = std::to_string(request.from) + "-";
    if (request.from > 0)
        curl_easy_setopt(easy, CURLOPT_RANGE, range.c_str());
    curl_easy_setopt(easy, CURLOPT_HEADERFUNCTION, on_header);
    curl_easy_setopt(easy, CURLOPT_HEADERDATA, &t);
    curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, on_data);
    curl_easy_setopt(easy, CURLOPT_WRITEDATA, &t);
    curl_easy_setopt(easy, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(easy, CURLOPT_XFERINFOFUNCTION, on_progress);
    curl_easy_setopt(easy, CURLOPT_XFERINFODATA, &t);
    CURLcode r = curl_easy_perform(easy);
    std::string lost, lost_why;  // the host that wasn't found
    std::vector<std::string> known;
    struct curl_slist *addresses = nullptr;
    while (lost_host(r, error) && known.size() < 4) {  // (4: a redirect may lead to a host that isn't found either)
        std::string port;
        lost.clear(), lost_why.clear();
        if (!host_of(easy, lost, port))
            break;
        char why[300] = "";
        if (ps4_net_why(lost.c_str(), why, sizeof why))
            lost_why = why;
        else if (r == CURLE_OPERATION_TIMEDOUT)
            lost_why = "its lookup took too long";
        if (std::find(known.begin(), known.end(), lost) != known.end())
            break;
        const std::string address = public_address(lost, lost_why);
        std::fprintf(stderr, "shell: download: %s not found (%s)%s%s\n", lost.c_str(), lost_why.c_str(),
                     address.empty() ? "" : "; public DNS says ", address.c_str());
        if (address.empty())
            break;
        known.push_back(lost);
        addresses = curl_slist_append(addresses, (lost + ":" + port + ":" + address).c_str());
        curl_easy_setopt(easy, CURLOPT_RESOLVE, addresses);
        error[0] = 0;
        t.head = {};
        r = curl_easy_perform(easy);
    }
    const bool unfound = lost_host(r, error) && !lost.empty();
    curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &answer.code);
    curl_easy_cleanup(easy);
    curl_slist_free_all(headers);
    curl_slist_free_all(addresses);
    answer.stopped = t.stopped;
    if (r == CURLE_OK)
        return answer;
    answer.certificate = r == CURLE_PEER_FAILED_VERIFICATION;
    if (r == CURLE_HTTP_RETURNED_ERROR) {
        if (request.api && (answer.code == 403 || answer.code == 429))
            answer.error = "GitHub turned the request down (HTTP " + std::to_string(answer.code) +
                           "): it allows 60 lists an hour without an account. Try again later.";
        else
            answer.error = "The server answered HTTP " + std::to_string(answer.code) + ".";
    } else if (r == CURLE_WRITE_ERROR && !t.stopped) {
        answer.error = "The file could not be written (is the PS4's storage full?).";
    } else if (unfound) {
        answer.error = "The PS4 could not find " + lost + (lost_why.empty() ? "" : " (" + lost_why + ")") +
                       ". Try Settings > Network > Test Internet Connection on the PS4, or set its DNS to 1.1.1.1.";
    } else {
        answer.error = std::string(error[0] ? error : curl_easy_strerror(r)) + ".";
    }
    return answer;
}

} // namespace shell
