// WinePS4's USB mouse (usbmouse.h), read as KBM-PS4 reads it (KBM-PS4/kbm/source/main.c): libSceUsbd
// (FreeBSD's libusb under sce names) detaches the system's driver from each boot mouse interface, claims
// it and reads its interrupt reports in a thread of its own, every report (a 1000 Hz mouse's too), with
// X and Y as wide as the report descriptor says (16 bits for most mice; libSceMouse gave a frame's worth
// at a time, polled once a frame, 8 reports at most). The descriptor is parsed for X, Y, the wheel and
// buttons 1-8; a mouse whose descriptor isn't understood is put in boot protocol (8-bit X/Y). A mouse
// that stops answering (unplugged) is given back and looked for again every 2 s.
#include "usbmouse.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

extern "C" {
int sceKernelLoadStartModule(const char *path, size_t args, const void *argp, unsigned flags, void *opt, int *res);
int sceKernelDlsym(int handle, const char *symbol, void **address);
int sceKernelUsleep(unsigned int usec);
void ps4_kit_set_thread_priority(int priority);
}

namespace shell {
namespace {

// libusb 1.0's structures as FreeBSD's libusb (libSceUsbd) has them (ps4-payload-sdk's usb.h)
struct UsbDeviceDescriptor {
    uint8_t bLength, bDescriptorType;
    uint16_t bcdUSB;
    uint8_t bDeviceClass, bDeviceSubClass, bDeviceProtocol, bMaxPacketSize0;
    uint16_t idVendor, idProduct, bcdDevice;
    uint8_t iManufacturer, iProduct, iSerialNumber, bNumConfigurations;
};
struct UsbEndpointDescriptor {
    uint8_t bLength, bDescriptorType, bEndpointAddress, bmAttributes;
    uint16_t wMaxPacketSize;
    uint8_t bInterval, bRefresh, bSynchAddress;
    const unsigned char *extra;
    int extra_length;
};
struct UsbInterfaceDescriptor {
    uint8_t bLength, bDescriptorType, bInterfaceNumber, bAlternateSetting, bNumEndpoints, bInterfaceClass,
        bInterfaceSubClass, bInterfaceProtocol, iInterface;
    const UsbEndpointDescriptor *endpoint;
    const unsigned char *extra;
    int extra_length;
};
struct UsbInterface {
    const UsbInterfaceDescriptor *altsetting;
    int num_altsetting;
};
struct UsbConfigDescriptor {
    uint8_t bLength, bDescriptorType;
    uint16_t wTotalLength;
    uint8_t bNumInterfaces, bConfigurationValue, iConfiguration, bmAttributes, MaxPower;
    const UsbInterface *interface;
    const unsigned char *extra;
    int extra_length;
};
struct UsbDevice;
struct UsbHandle;

constexpr uint32_t USBD_TIMEOUT = 0x80240007;  // libusb's -7 in sce numbering: nothing came

struct Usbd {
    int (*init)();
    long (*get_list)(UsbDevice ***);
    void (*free_list)(UsbDevice **, int);
    int (*device_descriptor)(UsbDevice *, UsbDeviceDescriptor *);
    int (*active_config)(UsbDevice *, UsbConfigDescriptor **);
    void (*free_config)(UsbConfigDescriptor *);
    uint8_t (*bus)(UsbDevice *);
    uint8_t (*address)(UsbDevice *);
    int (*open)(UsbDevice *, UsbHandle **);
    void (*close)(UsbHandle *);
    int (*detach)(UsbHandle *, int);
    int (*attach)(UsbHandle *, int);
    int (*claim)(UsbHandle *, int);
    int (*release)(UsbHandle *, int);
    int (*control)(UsbHandle *, uint8_t, uint8_t, uint16_t, uint16_t, unsigned char *, uint16_t, unsigned int);
    int (*interrupt)(UsbHandle *, unsigned char, unsigned char *, int, int *, unsigned int);
} usbd;

// ---- the HID report descriptor: where the mouse puts X, Y, the wheel and its buttons (KBM-PS4's parser) ----
struct Field {
    bool ok = false;
    int id = 0, off = 0, size = 0;
    bool sgn = false;
};
struct MouseFormat {
    bool uses_ids = false;
    Field x, y, wheel, button[8];
};

bool parse_mouse(const uint8_t *d, int n, MouseFormat *m) {
    *m = MouseFormat{};
    uint32_t page = 0, usages[16] = {}, umin = 0, umax = 0;
    int nus = 0, rsize = 0, rcount = 0, rid = 0, offs[16] = {};
    bool range = false;
    int32_t lmin = 0;
    for (int i = 0; i < n;) {
        const uint8_t p = d[i++];
        if (p == 0xfe) {  // a long item
            if (i >= n)
                break;
            i += 2 + d[i];
            continue;
        }
        int sz = p & 3;
        if (sz == 3)
            sz = 4;
        if (i + sz > n)
            break;
        uint32_t v = 0;
        for (int k = 0; k < sz; k++)
            v |= static_cast<uint32_t>(d[i + k]) << (8 * k);
        const int32_t sv = sz == 1 ? static_cast<int8_t>(v) : sz == 2 ? static_cast<int16_t>(v) : static_cast<int32_t>(v);
        i += sz;
        const int type = (p >> 2) & 3, tag = p >> 4;
        if (type == 1) {  // global
            if (tag == 0) page = v;
            else if (tag == 1) lmin = sv;
            else if (tag == 7) rsize = static_cast<int>(v);
            else if (tag == 8) rid = static_cast<int>(v), m->uses_ids = true;
            else if (tag == 9) rcount = static_cast<int>(v);
        } else if (type == 2) {  // local
            const uint32_t u = sz == 4 ? v : (page << 16) | v;
            if (tag == 0 && nus < 16) usages[nus++] = u;
            else if (tag == 1) umin = u, range = true;
            else if (tag == 2) umax = u, range = true;
        } else if (type == 0) {  // main
            if (tag == 8) {      // input
                int &off = offs[rid & 15];
                for (int k = 0; k < rcount; k++) {
                    uint32_t u = 0;
                    if (!(v & 1)) {  // (a constant: padding)
                        if (nus) u = usages[k < nus ? k : nus - 1];
                        else if (range && umin + static_cast<uint32_t>(k) <= umax) u = umin + static_cast<uint32_t>(k);
                    }
                    const Field f{true, rid, off, rsize, lmin < 0};
                    if (u == 0x00010030 && !m->x.ok) m->x = f;
                    else if (u == 0x00010031 && !m->y.ok) m->y = f;
                    else if (u == 0x00010038 && !m->wheel.ok) m->wheel = f;
                    else if ((u >> 16) == 9 && (u & 0xffff) >= 1 && (u & 0xffff) <= 8 && !m->button[(u & 0xffff) - 1].ok)
                        m->button[(u & 0xffff) - 1] = f;
                    off += rsize;
                }
            }
            nus = 0, range = false, umin = umax = 0;
        }
    }
    return m->x.ok && m->y.ok && m->x.id == m->y.id && m->x.size <= 32 && m->y.size <= 32;
}

int32_t get_field(const uint8_t *data, int len, const Field &f) {
    if (!f.ok || f.size <= 0 || f.size > 32)
        return 0;
    uint32_t v = 0;
    for (int k = 0; k < f.size; k++) {
        const int b = f.off + k;
        if ((b >> 3) >= len)
            break;
        if (data[b >> 3] & (1 << (b & 7)))
            v |= 1u << k;
    }
    if (f.sgn && f.size < 32 && (v & (1u << (f.size - 1))))
        v |= ~0u << f.size;
    return static_cast<int32_t>(v);
}

// ---- the mice ----
constexpr int MAX_MICE = 4;
struct Mouse {
    std::atomic<int> state{0};  // 0 free, 1 read, 2 stopped (to give back)
    UsbHandle *handle = nullptr;
    uint8_t bus = 0, address = 0, endpoint = 0;
    int iface = 0;
    uint16_t packet = 0, vid = 0, pid = 0;
    bool boot = false, detached = false;
    MouseFormat format;
    std::thread reader;
    std::atomic<bool> quit{false};
};
Mouse mice[MAX_MICE];
std::mutex take_lock;
int acc_dx = 0, acc_dy = 0, acc_wheel = 0;
uint32_t held_buttons[MAX_MICE] = {}, pressed_since = 0;
std::atomic<bool> stopping{false};
bool started = false;

void read_mouse(Mouse *m, int index) {
    ps4_kit_set_thread_priority(600);  // (above the desktop's loop: a report is never left waiting)
    uint8_t buf[64];
    int fails = 0;
    while (!stopping && !m->quit) {
        int got = 0;
        const int r = usbd.interrupt(m->handle, m->endpoint, buf, m->packet, &got, 50);
        if (r == 0 && got > 0) {
            fails = 0;
            int dx, dy, wheel = 0;
            uint32_t buttons = 0;
            if (m->boot) {
                if (got < 3)
                    continue;
                buttons = buf[0];
                dx = static_cast<int8_t>(buf[1]), dy = static_cast<int8_t>(buf[2]);
                if (got >= 4)
                    wheel = static_cast<int8_t>(buf[3]);
            } else {
                const uint8_t *data = buf;
                int len = got;
                if (m->format.uses_ids) {
                    if (buf[0] != static_cast<uint8_t>(m->format.x.id))
                        continue;  // (another report: extra keys)
                    data++, len--;
                }
                for (int i = 0; i < 8; i++)
                    if (m->format.button[i].ok && m->format.button[i].id == m->format.x.id && get_field(data, len, m->format.button[i]))
                        buttons |= 1u << i;
                dx = get_field(data, len, m->format.x);
                dy = get_field(data, len, m->format.y);
                if (m->format.wheel.ok && m->format.wheel.id == m->format.x.id)
                    wheel = get_field(data, len, m->format.wheel);
            }
            std::lock_guard guard(take_lock);
            acc_dx += dx, acc_dy += dy, acc_wheel += wheel;
            held_buttons[index] = buttons;
            pressed_since |= buttons;
        } else if (r != 0 && static_cast<uint32_t>(r) != USBD_TIMEOUT && r != -7) {
            if (++fails >= 50) {  // unplugged
                std::fprintf(stderr, "shell: USB mouse %04x:%04x gone\n", m->vid, m->pid);
                break;
            }
            sceKernelUsleep(20000);
        }
    }
    {
        std::lock_guard guard(take_lock);
        held_buttons[index] = 0;
    }
    m->state = 2;
}

void give_back(Mouse &m) {
    if (m.reader.joinable())
        m.reader.join();
    usbd.release(m.handle, m.iface);
    if (m.detached)
        usbd.attach(m.handle, m.iface);
    usbd.close(m.handle);
    m.handle = nullptr;
    m.state = 0;
}

// every boot mouse interface not read yet (never a Sony device: the controllers)
void scan() {
    for (Mouse &m : mice)
        if (m.state == 2)
            give_back(m);
    UsbDevice **list = nullptr;
    const long n = usbd.get_list(&list);
    if (n <= 0 || !list)
        return;
    for (long i = 0; i < n; i++) {
        UsbDevice *dev = list[i];
        UsbDeviceDescriptor dd{};
        if (usbd.device_descriptor(dev, &dd) != 0 || dd.idVendor == 0x054c)
            continue;
        const uint8_t bus = usbd.bus(dev), address = usbd.address(dev);
        UsbConfigDescriptor *cfg = nullptr;
        if (usbd.active_config(dev, &cfg) != 0 || !cfg)
            continue;
        for (int k = 0; k < cfg->bNumInterfaces; k++) {
            const UsbInterface &itf = cfg->interface[k];
            if (itf.num_altsetting < 1)
                continue;
            const UsbInterfaceDescriptor &id = itf.altsetting[0];
            if (id.bInterfaceClass != 3 || id.bInterfaceSubClass != 1 || id.bInterfaceProtocol != 2)
                continue;  // (HID, boot interface, mouse)
            uint8_t endpoint = 0;
            uint16_t packet = 0;
            for (int e = 0; e < id.bNumEndpoints; e++)
                if ((id.endpoint[e].bEndpointAddress & 0x80) && (id.endpoint[e].bmAttributes & 3) == 3) {
                    endpoint = id.endpoint[e].bEndpointAddress, packet = id.endpoint[e].wMaxPacketSize;
                    break;
                }
            if (!endpoint)
                continue;
            int slot = -1;
            bool known = false;
            for (int s = 0; s < MAX_MICE; s++) {
                if (mice[s].state == 0) {
                    if (slot < 0)
                        slot = s;
                } else if (mice[s].bus == bus && mice[s].address == address && mice[s].iface == id.bInterfaceNumber) {
                    known = true;
                }
            }
            if (known || slot < 0)
                continue;
            UsbHandle *h = nullptr;
            const int ro = usbd.open(dev, &h);
            if (ro != 0) {
                std::fprintf(stderr, "shell: USB mouse %04x:%04x: open 0x%x (libSceMouse reads it)\n", dd.idVendor, dd.idProduct, ro);
                continue;
            }
            const int kd = usbd.detach(h, id.bInterfaceNumber);
            const int cl = usbd.claim(h, id.bInterfaceNumber);
            if (cl != 0) {
                std::fprintf(stderr, "shell: USB mouse %04x:%04x iface %d: claim 0x%x (detach 0x%x; libSceMouse reads it)\n",
                             dd.idVendor, dd.idProduct, id.bInterfaceNumber, cl, kd);
                if (kd == 0)
                    usbd.attach(h, id.bInterfaceNumber);
                usbd.close(h);
                continue;
            }
            Mouse &m = mice[slot];
            m.handle = h, m.bus = bus, m.address = address, m.iface = id.bInterfaceNumber, m.endpoint = endpoint;
            m.packet = packet > 64 ? 64 : packet, m.vid = dd.idVendor, m.pid = dd.idProduct;
            m.detached = kd == 0, m.boot = false, m.quit = false;
            uint8_t rd[512];
            const int rl = usbd.control(h, 0x81, 6, 0x2200, id.bInterfaceNumber, rd, sizeof(rd), 1000);
            if (rl > 0 && parse_mouse(rd, rl, &m.format)) {
                std::fprintf(stderr, "shell: USB mouse %04x:%04x iface %d read as it sends: X %d bits, Y %d bits%s\n", dd.idVendor,
                             dd.idProduct, id.bInterfaceNumber, m.format.x.size, m.format.y.size, m.format.wheel.ok ? ", a wheel" : "");
            } else {
                const int rp = usbd.control(h, 0x21, 0x0b, 0, id.bInterfaceNumber, nullptr, 0, 500);  // SET_PROTOCOL boot
                m.boot = true;
                std::fprintf(stderr, "shell: USB mouse %04x:%04x iface %d: descriptor (%d bytes) not understood, boot protocol (0x%x)\n",
                             dd.idVendor, dd.idProduct, id.bInterfaceNumber, rl, rp);
            }
            m.state = 1;
            m.reader = std::thread(read_mouse, &m, slot);
        }
        usbd.free_config(cfg);
    }
    usbd.free_list(list, 1);
}

template <typename T> bool resolve(int module, const char *name, T &fn) {
    void *p = nullptr;
    if (sceKernelDlsym(module, name, &p) != 0 || !p)
        return false;
    fn = reinterpret_cast<T>(p);
    return true;
}

} // namespace

bool usbmouse_start() {
    const char *setting = std::getenv("WINEPS4_USB_MOUSE");
    if (started || (setting && !std::strcmp(setting, "0")))
        return started;
    const int module = sceKernelLoadStartModule("/system/common/lib/libSceUsbd.sprx", 0, nullptr, 0, nullptr, nullptr);
    if (module < 0) {
        std::fprintf(stderr, "shell: libSceUsbd did not load (0x%x): libSceMouse reads the mouse\n", module);
        return false;
    }
    const bool ok = resolve(module, "sceUsbdInit", usbd.init) && resolve(module, "sceUsbdGetDeviceList", usbd.get_list) &&
                    resolve(module, "sceUsbdFreeDeviceList", usbd.free_list) &&
                    resolve(module, "sceUsbdGetDeviceDescriptor", usbd.device_descriptor) &&
                    resolve(module, "sceUsbdGetActiveConfigDescriptor", usbd.active_config) &&
                    resolve(module, "sceUsbdFreeConfigDescriptor", usbd.free_config) && resolve(module, "sceUsbdGetBusNumber", usbd.bus) &&
                    resolve(module, "sceUsbdGetDeviceAddress", usbd.address) && resolve(module, "sceUsbdOpen", usbd.open) &&
                    resolve(module, "sceUsbdClose", usbd.close) && resolve(module, "sceUsbdDetachKernelDriver", usbd.detach) &&
                    resolve(module, "sceUsbdAttachKernelDriver", usbd.attach) && resolve(module, "sceUsbdClaimInterface", usbd.claim) &&
                    resolve(module, "sceUsbdReleaseInterface", usbd.release) && resolve(module, "sceUsbdControlTransfer", usbd.control) &&
                    resolve(module, "sceUsbdInterruptTransfer", usbd.interrupt);
    if (!ok) {
        std::fprintf(stderr, "shell: libSceUsbd lacks a function: libSceMouse reads the mouse\n");
        return false;
    }
    const int init = usbd.init();
    std::fprintf(stderr, "shell: libSceUsbd: init 0x%x; USB mice read as they send\n", init);
    if (init != 0 && init != 1)
        return false;
    started = true;
    scan();
    std::thread([] {
        while (!stopping) {
            sceKernelUsleep(2000000);
            if (!stopping)
                scan();
        }
    }).detach();
    return true;
}

UsbMouseTake usbmouse_take() {
    UsbMouseTake t;
    if (!started)
        return t;
    for (const Mouse &m : mice)
        if (m.state == 1)
            t.connected = true;
    std::lock_guard guard(take_lock);
    t.dx = acc_dx, t.dy = acc_dy, t.wheel = acc_wheel;
    acc_dx = acc_dy = acc_wheel = 0;
    for (uint32_t b : held_buttons)
        t.buttons |= b;
    t.pressed_between = pressed_since;
    pressed_since = 0;
    return t;
}

void usbmouse_stop() {
    if (!started)
        return;
    stopping = true;
    for (Mouse &m : mice)
        if (m.state != 0)
            give_back(m);
}

} // namespace shell

namespace shell {

// ---- libSceMouse without the PS4's pointer speed (v00.85) ----
// libSceMouse (/system/common/lib, read 2026-12-02: research/mouse) reads the kernel's mouse records from /dev/hid
// (ioctl 0x80104801: 16-bit X/Y, wheel, the user's handedness and pointer speed) and, unless the speed is the
// middle one (4 of 0-8), scales X and Y: above it a move larger than 0-1 counts is doubled (5, 6) or made 4 times
// (7, 8), below it a move larger than 1/3/7/15 counts is halved. Its one test, "cmp esi, 4; jne scale", is made
// to fall through here, in the copy of the library this process has: every speed then gives the mouse's counts,
// as a PC's raw input, and WinePS4's own speed setting moves the pointer.
extern "C" {
int sceKernelGetModuleList(int *handles, size_t num, size_t *actual);
int sceKernelMprotect(const void *addr, size_t len, int prot);
struct Ps4ModuleSegment {
    void *address;
    uint32_t size;
    int32_t prot;
};
struct Ps4ModuleInfo {
    size_t size;
    char name[256];
    Ps4ModuleSegment segment[4];
    uint32_t segment_count;
    uint8_t fingerprint[20];
};
int sceKernelGetModuleInfo(int handle, Ps4ModuleInfo *info);
}

bool mouse_unscale_patch() {
    static const uint8_t TEST[] = {0x83, 0xfe, 0x04, 0x75, 0x0e, 0x44, 0x89, 0x43, 0xf4, 0x41, 0x0f, 0xbf, 0x79, 0x0a};
    int handles[256];
    size_t count = 0;
    if (sceKernelGetModuleList(handles, 256, &count) != 0)
        return false;
    for (size_t i = 0; i < count && i < 256; i++) {
        Ps4ModuleInfo info{};
        info.size = sizeof(info);
        if (sceKernelGetModuleInfo(handles[i], &info) != 0 || std::strncmp(info.name, "libSceMouse", 11) != 0)
            continue;
        for (uint32_t s = 0; s < info.segment_count && s < 4; s++) {
            const Ps4ModuleSegment &seg = info.segment[s];
            if (!(seg.prot & 4) || !seg.address || seg.size < sizeof(TEST))  // (its code)
                continue;
            uint8_t *code = static_cast<uint8_t *>(seg.address);
            for (uint32_t at = 0; at + sizeof(TEST) <= seg.size; at++) {
                if (std::memcmp(code + at, TEST, sizeof(TEST)) != 0)
                    continue;
                uint8_t *jne = code + at + 3;
                uint8_t *page = reinterpret_cast<uint8_t *>(reinterpret_cast<uintptr_t>(jne) & ~uintptr_t(0x3fff));
                const int rw = sceKernelMprotect(page, 0x8000, 7);
                if (rw != 0) {
                    std::fprintf(stderr, "shell: libSceMouse's pointer speed stays (its code not writable: 0x%x)\n", rw);
                    return false;
                }
                jne[0] = 0x90, jne[1] = 0x90;
                sceKernelMprotect(page, 0x8000, seg.prot);
                std::fprintf(stderr, "shell: libSceMouse gives the mouse's counts at every pointer speed (patched at +0x%x)\n", at + 3);
                return true;
            }
            std::fprintf(stderr, "shell: libSceMouse's pointer speed test not found (another firmware's library)\n");
            return false;
        }
    }
    std::fprintf(stderr, "shell: libSceMouse not loaded: nothing patched\n");
    return false;
}

} // namespace shell
