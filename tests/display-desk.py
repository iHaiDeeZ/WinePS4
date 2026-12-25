#!/usr/bin/env python3
# (v01.57) A stand-in for the desktop on a PC: takes the display driver's messages as shell/winwindows.cpp does and
# writes what the screen would show: display-desk.py <socket> <folder>; a line on its stdin is the name of a picture to
# make (folder/<line>.png), the messages are in folder/desk.log. For a wineps4.so built for the PC, with
# PS4_DISPLAY_SOCKET at <socket> and stand-ins for ps4-kit's functions, set as Wine's graphics driver.
import mmap, os, socket, struct, sys, threading, time, zlib

SOCK, OUT = sys.argv[1], sys.argv[2]
HEAD = struct.Struct('<IIQiI4i2i4i4i')
W, H = 1920, 1080
windows, order, lock = {}, [], threading.Lock()
log = open(OUT + '/desk.log', 'w', buffering=1)
last = {}


def say(*a):
    print('%.2f' % (time.time() - t0), *a, file=log)


t0 = time.time()


class Win:
    def __init__(self):
        self.r = (0, 0, 0, 0)
        self.flags = 0
        self.bw = self.bh = 0
        self.px = bytearray()

    def resize(self, bw, bh):
        if (bw, bh) == (self.bw, self.bh):
            return
        px = bytearray(b'\0\0\0\xff' * (bw * bh))
        for y in range(min(bh, self.bh)):
            n = min(bw, self.bw) * 4
            px[y * bw * 4:y * bw * 4 + n] = self.px[y * self.bw * 4:y * self.bw * 4 + n]
        self.px, self.bw, self.bh = px, bw, bh


def frame(w, rect, flags, data, rgba):
    l, t, r, b = rect
    cols, rows = r - l, b - t
    if flags & 2 and w.bw == W and w.bh == H:
        say('   FIT', cols, rows)
        dw, dh = min(W, H * cols // rows), min(H, W * rows // cols)
        x0, y0 = (W - dw) // 2, (H - dh) // 2
        for y in range(dh):
            sy = y * rows // dh
            row = b''.join(data[(sy * cols + x * cols // dw) * 4:(sy * cols + x * cols // dw) * 4 + 4] for x in range(dw))
            w.px[((y0 + y) * W + x0) * 4:((y0 + y) * W + x0 + dw) * 4] = row
        return
    if l < 0 or t < 0 or r > w.bw or b > w.bh:
        say('   OUTSIDE', rect, w.bw, w.bh)
        return
    for y in range(rows):
        w.px[((t + y) * w.bw + l) * 4:((t + y) * w.bw + r) * 4] = data[y * cols * 4:(y + 1) * cols * 4]


def read(c, n):
    b = b''
    while len(b) < n:
        d = c.recv(n - len(b))
        if not d:
            raise EOFError
        b += d
    return b


def client(c):
    shm = {}
    names = {1: 'HELLO', 2: 'WINDOW', 3: 'PIXELS', 4: 'TITLE', 5: 'DESTROY', 6: 'RAISE', 7: 'TEXT', 8: 'CURSOR', 9: 'FRAME'}
    pid = 0
    try:
        while True:
            h = HEAD.unpack(read(c, HEAD.size))
            typ, size, hwnd, p, flags = h[:5]
            rect, bw, bh, cl, cap = h[5:9], h[9], h[10], h[11:15], h[15:19]
            pid = p
            data = read(c, size - HEAD.size)
            what = '%s %x flags %#x rect %s surface %dx%d client %s' % (names.get(typ), hwnd, flags, rect, bw, bh, cl if typ != 9 else '')
            if last.get(typ) != what:
                say(pid, what)
                last[typ] = what
            with lock:
                if typ == 2:
                    w = windows.setdefault(hwnd, Win())
                    w.r, w.flags = rect, flags
                    if bw > 0 and bh > 0:
                        w.resize(bw, bh)
                    if hwnd not in order:
                        order.append(hwnd)
                elif typ == 3:
                    w = windows.setdefault(hwnd, Win())
                    w.resize(bw, bh)
                    if not flags & 1:
                        d = bytearray(data)
                        d[0::4], d[2::4] = data[2::4], data[0::4]
                        data = bytes(d)
                    frame(w, rect, flags, data, flags & 1)
                elif typ == 9:
                    w = windows.setdefault(hwnd, Win())
                    w.resize(bw, bh)
                    slot, num, count = cl[0] & 1, cl[1], cl[2]
                    if num not in shm:
                        name = '/dev/shm/wineps4-frames-%d-%d' % (pid, num)
                        f = open(name, 'r+b')
                        shm[num] = mmap.mmap(f.fileno(), 0)
                    m = shm[num]
                    slot_size = struct.unpack_from('<I', m, 4)[0]
                    n = (rect[2] - rect[0]) * (rect[3] - rect[1]) * 4
                    frame(w, rect, flags, bytes(m[4096 + slot * slot_size:4096 + slot * slot_size + n]), 1)
                    struct.pack_into('<I', m, 16 + 4 * slot, count & 0xffffffff)
                    struct.pack_into('<I', m, 24, count & 0xffffffff)
                elif typ == 5:
                    windows.pop(hwnd, None)
                    if hwnd in order:
                        order.remove(hwnd)
                elif typ == 6 and hwnd in order:
                    order.remove(hwnd)
                    order.append(hwnd)
    except EOFError:
        pass


def png(path):
    screen = bytearray(b'\x60\x20\x60\xff' * (W * H))  # purple: the desktop shows
    with lock:
        for hwnd in order:
            w = windows.get(hwnd)
            if not w or not w.flags & 1 or w.flags & 0x40:
                continue
            x, y, r, b = w.r
            ww, hh = min(r - x, w.bw), min(b - y, w.bh)
            for yy in range(hh):
                if not 0 <= y + yy < H:
                    continue
                a, e = max(0, x), min(W, x + ww)
                if a < e:
                    screen[((y + yy) * W + a) * 4:((y + yy) * W + e) * 4] = w.px[(yy * w.bw + a - x) * 4:(yy * w.bw + e - x) * 4]
    raw = b''.join(b'\0' + bytes(screen[y * W * 4:(y + 1) * W * 4]) for y in range(0, H))

    def ch(t, d):
        return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d))
    open(path, 'wb').write(b'\x89PNG\r\n\x1a\n' + ch(b'IHDR', struct.pack('>IIBBBBB', W, H, 8, 6, 0, 0, 0)) +
                           ch(b'IDAT', zlib.compress(raw, 1)) + ch(b'IEND', b''))


def serve():
    try:
        os.unlink(SOCK)
    except OSError:
        pass
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.bind(SOCK)
    s.listen(16)
    while True:
        c, _ = s.accept()
        threading.Thread(target=client, args=(c,), daemon=True).start()


threading.Thread(target=serve, daemon=True).start()
n = 0
while True:  # a line on stdin: a screenshot of that name
    line = sys.stdin.readline()
    if not line:
        break
    say('--- shot', line.strip())
    png(OUT + '/' + line.strip() + '.png')
