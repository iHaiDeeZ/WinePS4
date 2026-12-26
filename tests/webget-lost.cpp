// The desktop's downloads when the console's DNS finds no host (shell/webget.cpp, v01.59), on Linux with the internet:
//   g++ -std=c++20 -g -fsanitize=address,undefined tests/webget-lost.cpp -o /tmp/webget-lost -lcurl -lpthread && /tmp/webget-lost
// getaddrinfo is this program's own, libcurl's calls too: it finds nothing. The rest is real.
#define WINEPS4_CA_FILE "/etc/ssl/certs/ca-certificates.crt"
#include "../shell/webget.cpp"
#include "../../ps4-kit/runtime/ps4_dns.h"

#include <netdb.h>
#include <unistd.h>

static bool asked_public = false, slow = false;
extern "C" {
int getaddrinfo(const char *node, const char *, const struct addrinfo *, struct addrinfo **) {
    if (slow)
        sleep(22);
    std::printf("  (asked for %s)\n", node);
    return EAI_NONAME;
}
int ps4_net_why(const char *, char *text, size_t size) { return slow ? 0 : (std::snprintf(text, size, "the test's DNS is off"), 1); }
int ps4_net_resolve_at(const char *name, const uint32_t *servers, int count, char *text, size_t size, char *why, size_t why_size) {
    uint32_t address = 0;
    std::string reason;
    asked_public = true;
    const bool found = ps4dns::ask(name, servers, count, address, reason);
    std::snprintf(why, why_size, "%s", reason.c_str());
    in_addr a{address};
    inet_ntop(AF_INET, &a, text, static_cast<socklen_t>(size));
    return found;
}
}

int main(int argc, char **) {
    using namespace shell;
    slow = argc > 1;
    int failed = 0;
    const auto get = [&](const char *what, const char *url, bool right, const char *says) {
        size_t bytes = 0;
        WebRequest request;
        request.url = url;
        request.https_only = true;
        request.write = [&](const char *, size_t n) { return bytes += n, true; };
        asked_public = false;
        const WebAnswer a = web_get(request);
        const bool ok = a.error.empty() == right && (right ? bytes > 0 : a.error.find(says) != std::string::npos);
        failed += !ok;
        std::printf("%s %s: HTTP %ld, %zu bytes, \"%s\"\n", ok ? "ok  " : "FAIL", what, a.code, bytes, a.error.c_str());
    };
    // GitHub sends on to a second host, not found either
    get("a release's file", "https://github.com/doitsujin/dxvk/releases/download/v2.4/dxvk-native-2.4-steamrt-sniper.tar.gz", true, "");
    if (!slow) {
        get("a name nobody has", "https://no-such-host.invalid/x", false, "could not find no-such-host.invalid (the test's DNS is off; public DNS: ");
        setenv("WINEPS4_PUBLIC_DNS", "0", 1);
        get("public DNS switched off", "https://github.com/", false, "could not find github.com (the test's DNS is off).");
        if (asked_public)
            std::printf("FAIL public DNS was asked\n"), failed++;
    }
    return failed != 0;
}
