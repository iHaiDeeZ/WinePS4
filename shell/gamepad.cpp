// The PS4's controllers for Windows programs (gamepad.h)
#include "gamepad.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <mutex>
#include <vector>

#include <fcntl.h>
#include <pthread.h>
#include <sys/socket.h>
#include <unistd.h>

#include "../port/include/ps4_pad.h"
#include "shell.h"

namespace shell {
namespace {

// OpenOrbis' sockaddr_un is a Linux one: the PS4 (FreeBSD) has a length byte first
struct BsdSockaddrUn {
    uint8_t len;
    uint8_t family;
    char path[104];
};

struct Rumble {
    uint16_t large = 0, small = 0;
    double until = 0;      // 0: until the next
    bool pending = false;  // (a new one: its duration counts from when the desktop first sees it)
    uint32_t duration_ms = 0;
};

std::mutex lock;
std::vector<int> clients;            // the buses connected (one, normally: MountMgr's winedevice.exe)
PadState states[PS4_PAD_COUNT];      // what was sent last
double sent_at[PS4_PAD_COUNT];       // and when
Rumble rumbles[PS4_PAD_COUNT];

ps4_pad_message message_of(int index, const PadState &s) {
    ps4_pad_message m{};
    m.type = PS4_PAD_STATE;
    m.index = static_cast<uint32_t>(index);
    m.value = s.connected ? 1 : 0;
    m.buttons = s.buttons;
    m.left_trigger = s.left_trigger;
    m.right_trigger = s.right_trigger;
    m.lx = s.lx, m.ly = s.ly, m.rx = s.rx, m.ry = s.ry;
    return m;
}

// (lock held) one message to a bus; a bus that can't take it (stands, or a part of a message would be
// left in its socket) is dropped: it connects again, and gets every controller then
// (FreeBSD's MSG_DONTWAIT, this write only: OpenOrbis' header has Linux's 0x40, FreeBSD's MSG_WAITALL. v00.72 set
// O_NONBLOCK on the socket instead, which made its reader's read fail at once too: the bus was dropped and
// connected again every second, 2514 times in a session, its controllers removed and made again each time)
constexpr int BSD_MSG_DONTWAIT = 0x80;

bool send_to(int fd, const ps4_pad_message &m) {
    const ssize_t sent = send(fd, &m, sizeof(m), BSD_MSG_DONTWAIT);
    return sent == static_cast<ssize_t>(sizeof(m));
}

void drop(int fd) {
    clients.erase(std::remove(clients.begin(), clients.end(), fd), clients.end());
    shutdown(fd, SHUT_RDWR);  // (its reader thread closes it)
}

bool read_all(int fd, void *data, size_t size) {
    char *p = static_cast<char *>(data);
    while (size) {
        const ssize_t got = read(fd, p, size);
        if (got < 0 && errno == EINTR)
            continue;
        if (got <= 0)
            return false;
        p += got, size -= got;
    }
    return true;
}

void *client_thread(void *arg) {
    const int fd = static_cast<int>(reinterpret_cast<intptr_t>(arg));
    ps4_thread_register();
    ps4_thread_name("controller bus");
    ps4_pad_message m;
    int pid = 0;
    while (read_all(fd, &m, sizeof(m))) {
        if (m.type == PS4_PAD_HELLO) {
            pid = m.value;
            std::fprintf(stderr, "shell: controllers: process %d's bus connected\n", pid);
            std::lock_guard guard(lock);
            clients.push_back(fd);  // (written without waiting: send_to; this thread's reads wait)
            for (int i = 0; i < PS4_PAD_COUNT; i++)
                if (states[i].connected && !send_to(fd, message_of(i, states[i]))) {
                    drop(fd);
                    break;
                }
            continue;
        }
        if (m.type == PS4_PAD_RUMBLE && m.index < PS4_PAD_COUNT) {
            std::lock_guard guard(lock);
            Rumble &r = rumbles[m.index];
            r.large = m.large, r.small = m.small;
            r.duration_ms = m.duration_ms;
            r.pending = true;
        }
    }
    {
        std::lock_guard guard(lock);
        clients.erase(std::remove(clients.begin(), clients.end(), fd), clients.end());
        for (Rumble &r : rumbles)
            r = Rumble{};  // (its programs' rumble ends with it)
    }
    close(fd);
    std::fprintf(stderr, "shell: controllers: process %d's bus left\n", pid);
    return nullptr;
}

void *listen_thread(void *arg) {
    const int server = static_cast<int>(reinterpret_cast<intptr_t>(arg));
    ps4_thread_register();
    ps4_thread_name("controllers");
    for (;;) {
        const int fd = accept(server, nullptr, nullptr);
        if (fd < 0) {
            if (errno == EINTR)
                continue;
            std::fprintf(stderr, "shell: controllers: accept: %s\n", std::strerror(errno));
            return nullptr;
        }
        pthread_t thread;
        if (pthread_create(&thread, nullptr, client_thread, reinterpret_cast<void *>(static_cast<intptr_t>(fd))) == 0)
            pthread_detach(thread);
        else
            close(fd);
    }
}

} // namespace

void gamepad_start() {
    const int server = socket(AF_UNIX, SOCK_STREAM, 0);
    if (server < 0) {
        std::fprintf(stderr, "shell: controllers: socket: %s\n", std::strerror(errno));
        return;
    }
    BsdSockaddrUn addr{};
    addr.len = sizeof(addr);
    addr.family = AF_UNIX;
    std::strncpy(addr.path, PS4_PAD_SOCKET, sizeof(addr.path) - 1);
    unlink(PS4_PAD_SOCKET);
    if (bind(server, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) < 0 || listen(server, 4) < 0) {
        std::fprintf(stderr, "shell: controllers: %s: %s\n", PS4_PAD_SOCKET, std::strerror(errno));
        close(server);
        return;
    }
    pthread_t thread;
    if (pthread_create(&thread, nullptr, listen_thread, reinterpret_cast<void *>(static_cast<intptr_t>(server))) == 0)
        pthread_detach(thread);
    std::fprintf(stderr, "shell: controllers: programs' controllers at %s\n", PS4_PAD_SOCKET);
}

void gamepad_set(int index, const PadState &state) {
    if (index < 0 || index >= PS4_PAD_COUNT)
        return;
    std::lock_guard guard(lock);
    if (states[index] == state)
        return;
    if (!states[index].connected && !state.connected)
        return;
    // (v01.65) A stick that is held never stands quite still, and every report costs Windows' side some 33 requests to
    // wineserver, before the game's threads: a difference of under 1 % of a stick's way, with nothing else new, waits up to
    // 100 ms for a larger one. WINEPS4_PAD_EXACT=1: every difference at once, as before.
    static const bool exact = [] {
        const char *v = std::getenv("WINEPS4_PAD_EXACT");
        return v && !std::strcmp(v, "1");
    }();
    const PadState &was = states[index];
    const auto near = [](int a, int b) { return std::abs(a - b) <= 300; };
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    const double t = now.tv_sec + now.tv_nsec / 1e9;
    if (!exact && was.connected == state.connected && was.buttons == state.buttons && was.left_trigger == state.left_trigger &&
        was.right_trigger == state.right_trigger && near(was.lx, state.lx) && near(was.ly, state.ly) && near(was.rx, state.rx) &&
        near(was.ry, state.ry) && t - sent_at[index] < 0.1)
        return;
    sent_at[index] = t;
    states[index] = state;
    const ps4_pad_message m = message_of(index, state);
    for (size_t i = 0; i < clients.size();) {
        const int fd = clients[i];
        if (send_to(fd, m))
            i++;
        else
            drop(fd);
    }
}

bool gamepad_bus_connected() {
    std::lock_guard guard(lock);
    return !clients.empty();
}

void gamepad_rumble(int index, double now, uint16_t *large, uint16_t *small) {
    *large = *small = 0;
    if (index < 0 || index >= PS4_PAD_COUNT)
        return;
    std::lock_guard guard(lock);
    Rumble &r = rumbles[index];
    if (r.pending) {
        r.pending = false;
        r.until = r.duration_ms ? now + r.duration_ms / 1000.0 : 0;
    }
    if (r.until && now >= r.until)
        r.large = r.small = 0, r.until = 0;
    *large = r.large;
    *small = r.small;
}

} // namespace shell
