#!/usr/bin/env python3
"""The updates' downloads (shell/updates.cpp and webget.cpp, v01.58) against a server on this PC. On Linux, from the
repository root (needs a C++20 compiler and libcurl's headers: libcurl4-openssl-dev; openssl for the certificate):

    python3 tests/updates-net.py                 # builds tests/updates-net.cpp and runs every case
    python3 tests/updates-net.py --sanitize      # the same with the address and undefined behaviour sanitizers
    python3 tests/updates-net.py cut wrong_hash  # these cases only
    python3 tests/updates-net.py --program FILE  # one built before

Each case has folders of its own for /data/WinePS4 and /data/pkg; the program's pauses are 50 times shorter."""
import argparse
import hashlib
import http.server
import json
import os
import random
import re
import shutil
import socket
import ssl
import subprocess
import sys
import tempfile
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
NAME = "WinePS4-v01.59.pkg"
FILE = random.Random(1).randbytes(3_000_000)
OTHER = random.Random(2).randbytes(3_000_000)


class Server:
    """GitHub's place: the list at /api, the packages at /dl/, sent on to /file/ as GitHub does"""

    def __init__(self, tls=None):
        self.lock = threading.Lock()
        self.releases = [release()]
        self.releases_later = None  # ... from the second time on
        self.api_code = 200
        self.api_text = None
        self.api_hangs = False
        self.api_cuts = []        # the next lists' connections are cut after so many bytes
        self.data = FILE
        self.ranges = True
        self.bad_range = False    # 206 with other bytes than asked for
        self.no_length = False
        self.codes = []           # the next answers' codes for the file
        self.cuts = []            # ... and after how many bytes the connection is cut
        self.rate = 0             # bytes a second, 0: all at once
        self.asked = []           # what was asked for: ("api", None), ("file", "bytes=5-")
        server = self

        class Handler(http.server.BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def log_message(self, *args):
                pass

            def do_GET(self):
                try:
                    server.answer(self)
                except OSError:
                    self.close_connection = True

        class Httpd(http.server.ThreadingHTTPServer):
            daemon_threads = True

            def handle_error(self, *args):
                pass

        self.httpd = Httpd(("127.0.0.1", 0), Handler)
        if tls:
            self.httpd.socket = tls.wrap_socket(self.httpd.socket, server_side=True)
        self.base = f"{'https' if tls else 'http'}://127.0.0.1:{self.httpd.server_address[1]}"
        threading.Thread(target=self.httpd.serve_forever, daemon=True).start()

    def files_asked(self):
        with self.lock:
            return [r for kind, r in self.asked if kind == "file"]

    def api_asked(self):
        with self.lock:
            return sum(kind == "api" for kind, _ in self.asked)

    def answer(self, h):
        if h.path.startswith("/api"):
            with self.lock:
                self.asked.append(("api", None))
            if self.api_hangs:
                time.sleep(20)
            text = self.api_text
            if self.releases_later and self.api_asked() > 1:
                self.releases = self.releases_later
            if text is None:
                text = json.dumps(self.releases).replace("BASE", self.base)
            body = text.encode()
            h.send_response(self.api_code)
            h.send_header("Content-Length", str(len(body)))
            h.end_headers()
            if self.api_cuts:
                h.wfile.write(body[:self.api_cuts.pop(0)])
                h.close_connection = True
                h.connection.shutdown(socket.SHUT_RDWR)
                return
            h.wfile.write(body)
            return
        if h.path.startswith("/dl/"):
            h.send_response(302)
            h.send_header("Location", h.path.replace("/dl/", "/file/") + "?signed=1")
            h.send_header("Content-Length", "0")
            h.end_headers()
            return
        asked = h.headers.get("Range")
        with self.lock:
            self.asked.append(("file", asked))
            code = self.codes.pop(0) if self.codes else 200
            cut = self.cuts.pop(0) if self.cuts else None
        if code != 200:
            h.send_response(code)
            h.send_header("Content-Length", "5")
            h.end_headers()
            h.wfile.write(b"sorry")
            return
        first = int(re.fullmatch(r"bytes=(\d+)-", asked).group(1)) if asked else 0
        data = self.data
        if asked and self.ranges and first >= len(data):
            h.send_response(416)
            h.send_header("Content-Range", f"bytes */{len(data)}")
            h.send_header("Content-Length", "0")
            h.end_headers()
            return
        if asked and self.ranges:
            if self.bad_range:
                first = 0
            h.send_response(206)
            h.send_header("Content-Range", f"bytes {first}-{len(data) - 1}/{len(data)}")
            data = data[first:]
        else:
            h.send_response(200)
        if self.no_length:
            h.send_header("Connection", "close")
            h.close_connection = True
        else:
            h.send_header("Content-Length", str(len(data)))
        h.end_headers()
        if cut is not None:
            data = data[:cut]
        for at in range(0, len(data), 20000):
            h.wfile.write(data[at:at + 20000])
            if self.rate:
                time.sleep(20000 / self.rate)
        if cut is not None:
            h.close_connection = True
            h.connection.shutdown(socket.SHUT_RDWR)


def release(version="01.59", data=FILE, **asset):
    a = {"name": f"WinePS4-v{version}.pkg", "state": "uploaded", "size": len(data), "digest": "sha256:" + hashlib.sha256(data).hexdigest(),
         "browser_download_url": f"BASE/dl/v{version}/WinePS4-v{version}.pkg"}
    a.update(asset)
    return {"tag_name": "v" + version, "draft": False, "prerelease": False, "published_at": "2026-12-26T10:00:00Z", "body": "**Faster** games", "assets": [a]}


class App:
    """The program, as one run of WinePS4"""

    def __init__(self, case, version="01.58", **env):
        self.lines, self.log = [], []
        self.changed = threading.Condition()
        full = dict(os.environ, UPD_DATA=case.data, UPD_PKG=case.pkg, UPD_API=case.server.base + "/api", UPD_DOWNLOADS=case.server.base + "/dl/",
                    UPD_VERSION=version, UPD_RESERVE="1000000", UPD_CA=case.ca)
        full.update(env)
        self.p = subprocess.Popen([PROGRAM], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=full, text=True, encoding="utf-8")
        threading.Thread(target=self.read, args=(self.p.stdout, self.lines), daemon=True).start()
        threading.Thread(target=self.read, args=(self.p.stderr, self.log), daemon=True).start()
        case.apps.append(self)

    def read(self, stream, to):
        for line in stream:
            with self.changed:
                to.append(line.rstrip("\r\n"))
                self.changed.notify_all()

    def say(self, text):
        self.p.stdin.write(text + "\n")
        self.p.stdin.flush()

    def wait(self, pattern, since=0, seconds=15):
        """The first line from `since` on that matches; its number + 1"""
        end = time.monotonic() + seconds
        with self.changed:
            at = since
            while True:
                for i in range(at, len(self.lines)):
                    if re.search(pattern, self.lines[i]):
                        return i + 1
                at = max(at, len(self.lines))
                left = end - time.monotonic()
                assert left > 0 and (self.p.poll() is None or left > 0), f"no line like {pattern!r}"
                self.changed.wait(min(left, 0.2))

    def now(self):
        with self.changed:
            return len(self.lines)

    def card(self):
        with self.changed:
            return next((line for line in reversed(self.lines) if line.startswith("card")), "")

    def toasts(self):
        with self.changed:
            return [line[6:] for line in self.lines if line.startswith("toast")]

    def leave(self, seconds=5):
        started = time.monotonic()
        self.say("exit")
        code = self.p.wait(seconds + 10)
        took = time.monotonic() - started
        assert code == 0, f"it ended with {code}"
        assert took < seconds, f"leaving took {took:.1f} s"


class Case:
    def __init__(self, folder):
        self.data, self.pkg = os.path.join(folder, "data"), os.path.join(folder, "pkg")
        self.folder, self.ca = folder, ""
        os.makedirs(self.data)
        self.server = Server()
        self.apps = []

    def app(self, **env):
        return App(self, **env)

    def path(self, name=NAME):
        return os.path.join(self.pkg, name)

    def write(self, name, data):
        os.makedirs(self.pkg, exist_ok=True)
        with open(self.path(name), "wb") as f:
            f.write(data)

    def read(self, name=NAME):
        with open(self.path(name), "rb") as f:
            return f.read()

    def files(self):
        return sorted(os.listdir(self.pkg)) if os.path.isdir(self.pkg) else []

    def whole(self, data=FILE):
        assert self.files() == [NAME] and self.read() == data, self.files()

    def notes(self):
        with open(os.path.join(self.data, "updates.txt"), encoding="utf-8") as f:
            return dict(line.rstrip("\n").split("=", 1) for line in f if "=" in line and line[0] != "#")

    def set_notes(self, **notes):
        with open(os.path.join(self.data, "updates.txt"), "w", encoding="utf-8", newline="\n") as f:
            f.writelines(f"{k}={v}\n" for k, v in notes.items())


def plain(c):
    """Found, downloaded, told; the next start asks nothing and reads nothing again"""
    a = c.app()
    a.wait("card ready")
    a.wait("toast .*is in /data/pkg")
    c.whole()
    assert a.toasts()[-1] == "WinePS4 v01.59 is in /data/pkg: close WinePS4 and install it with GoldHEN's Package Installer"
    time.sleep(0.5)
    a.leave()
    assert c.server.api_asked() == 1 and c.server.files_asked() == [None]
    assert c.notes()["told"] == c.notes()["told_ready"] == "01.59"
    b = c.app()
    b.wait("card ready")
    time.sleep(1)
    b.leave()
    assert c.server.api_asked() == 1 and len(c.server.files_asked()) == 1 and not b.toasts() and not any("looking" in x for x in b.lines)


def told_first(c):
    c.server.rate = 1_500_000
    a = c.app()
    a.wait(r"toast WinePS4 v01\.59 is out: downloading to /data/pkg$")
    a.wait(r"card downloading .*downloading \d+% of")
    a.wait("card ready")
    a.leave()


def told_once(c):
    """Killed in the middle of the download, as a restart of WinePS4 does: the toast doesn't come again"""
    c.server.rate = 300_000
    a = c.app()
    a.wait(r"toast .*is out: downloading to /data/pkg$")
    a.wait(r"card downloading 0 [1-9]\d{5}")
    time.sleep(0.5)
    a.p.kill()
    a.p.wait()
    assert c.notes()["told"] == "01.59"
    c.server.rate = 0
    b = c.app()
    b.wait("card ready")
    b.wait("toast .*is in /data/pkg")
    b.leave()
    assert len(b.toasts()) == 1, b.toasts()


def cut(c):
    """Connections cut again and again: each goes on where the last ended"""
    c.server.cuts = [500_000, 300_000, 0, 700_001]
    a = c.app()
    a.wait("card again")
    a.wait("card ready")
    a.leave()
    c.whole()
    assert c.server.files_asked() == [None, "bytes=500000-", "bytes=800000-", "bytes=800000-", "bytes=1500001-"], c.server.files_asked()


def cut_for_ever(c):
    """Tried less and less often, then no more"""
    c.server.cuts = [0] * 100
    a = c.app()
    a.wait("card failed .*It stopped too often", seconds=150)
    n = len(c.server.files_asked())
    assert n == 11, n
    time.sleep(1)
    assert len(c.server.files_asked()) == n
    c.server.cuts = []
    a.say("download")
    a.wait("card ready")
    a.leave()
    c.whole()


def no_ranges(c):
    c.server.ranges = False
    c.server.cuts = [1_000_000]
    a = c.app()
    a.wait("card ready")
    a.leave()
    c.whole()
    assert c.server.files_asked() == [None, "bytes=1000000-"]


def no_ranges_for_ever(c):
    """The same 20 MB each time are no progress: tried less and less often, then no more"""
    c.server.data = random.Random(3).randbytes(40_000_000)
    c.server.releases = [release(data=c.server.data)]
    c.server.ranges = False
    c.server.cuts = [20_000_000] * 100
    a = c.app()
    a.wait("card failed .*It stopped too often", seconds=150)
    a.leave()
    assert len(c.server.files_asked()) == 11, len(c.server.files_asked())


def bad_ranges(c):
    """206 with the file from its start: not put after the part"""
    c.server.bad_range = True
    c.server.cuts = [1_000_000]
    a = c.app()
    a.wait("card ready")
    a.leave()
    c.whole()
    assert c.server.files_asked() == [None, "bytes=1000000-", None]


def no_length(c):
    c.server.no_length = True
    c.server.cuts = [1_000_000]
    a = c.app()
    a.wait("card ready")
    a.leave()
    c.whole()


def restart(c):
    """The app left during the download: the next one reads the part and goes on"""
    c.server.rate = 2_000_000
    a = c.app()
    a.wait(r"card downloading 0 [1-9]\d{5}")
    a.leave()
    have = os.path.getsize(c.path(NAME + ".part"))
    assert 0 < have < len(FILE) and c.files() == [NAME + ".part"]
    c.server.rate = 0
    b = c.app()
    b.wait("card ready")
    b.leave()
    c.whole()
    assert c.server.files_asked() == [None, f"bytes={have}-"] and c.server.api_asked() == 1


def killed(c):
    c.server.rate = 2_000_000
    a = c.app()
    a.wait(r"card downloading 0 1\d{6}")
    a.p.kill()
    a.p.wait()
    c.server.rate = 0
    b = c.app()
    b.wait("card ready")
    b.leave()
    c.whole()


def damaged_part(c):
    """A part whose bytes are wrong: seen at the end, then all of it again"""
    c.server.rate = 2_000_000
    a = c.app()
    a.wait(r"card downloading 0 [1-9]\d{5}")
    a.leave()
    part = bytearray(c.read(NAME + ".part"))
    part[1000] ^= 1
    c.write(NAME + ".part", part)
    c.server.rate = 0
    b = c.app()
    b.wait("card ready")
    b.leave()
    c.whole()
    assert c.server.files_asked()[-1] is None and c.server.api_asked() == 2


def part_too_long(c):
    c.server.cuts = [0] * 3
    a = c.app()
    a.wait("card again")
    a.leave()
    c.write(NAME + ".part", FILE + b"more")
    c.server.cuts = []
    b = c.app()
    b.wait("card ready")
    b.leave()
    c.whole()


def part_whole(c):
    """All of it was there, only its name was missing: nothing is asked for"""
    c.server.cuts = [100]
    a = c.app()
    a.wait("card again")
    a.leave()
    n = len(c.server.files_asked())
    c.write(NAME + ".part", FILE)
    b = c.app()
    b.wait("card ready")
    b.leave()
    c.whole()
    assert len(c.server.files_asked()) == n


def replaced(c):
    """Another file under the same name on GitHub: the old one's part is not gone on with"""
    c.server.rate = 2_000_000
    a = c.app()
    a.wait(r"card downloading 0 [1-9]\d{5}")
    c.server.releases, c.server.data, c.server.rate = [release(data=OTHER)], OTHER, 0
    a.say("check")
    a.wait("card ready")
    a.leave()
    c.whole(OTHER)
    assert c.server.files_asked()[-1] is None


def replaced_meanwhile(c):
    """The list came before the file was replaced: the checksum differs, the list is asked for again"""
    c.server.data = OTHER
    c.server.releases_later = [release(data=OTHER)]
    a = c.app()
    a.wait("card ready")
    a.leave()
    c.whole(OTHER)
    assert c.server.api_asked() == 2


def newer_yet(c):
    """v01.60 while v01.59 is half there: its part goes, a file of someone else's stays"""
    c.write("WinePS4-v01.40.pkg.part", b"someone's")
    c.server.rate = 2_000_000
    a = c.app()
    a.wait(r"card downloading 0 [1-9]\d{5}")
    c.server.releases, c.server.rate = [release(), release("01.60")], 0
    a.say("check")
    a.wait(r"card ready .*v01\.60 is in")
    a.leave()
    assert c.files() == ["WinePS4-v01.40.pkg.part", "WinePS4-v01.60.pkg"], c.files()


def wrong_hash(c):
    c.server.data = OTHER
    a = c.app()
    a.wait("card failed .*checksum")
    time.sleep(1)
    assert c.server.files_asked() == [None, None] and c.server.api_asked() == 2 and c.files() == []
    a.leave()
    b = c.app()
    b.wait("card failed")
    time.sleep(1)
    assert len(c.server.files_asked()) == 2
    c.server.data = FILE
    b.say("download")
    b.wait("card ready")
    b.leave()
    c.whole()


def wrong_size(c):
    for data in (FILE + b"x", FILE[:-1]):
        for hidden in (False, True):
            case = Case(tempfile.mkdtemp(dir=c.folder))
            case.server.data, case.server.no_length = data, hidden
            a = case.app()
            if hidden and len(data) < len(FILE):
                a.wait("card again .*ended early")  # (as a cut connection looks)
            else:
                a.wait("card failed .*another size")
            a.leave()
            assert NAME not in case.files()


def not_found(c):
    c.server.codes = [404] * 10
    a = c.app()
    a.wait("card failed .*no longer at its address")
    assert len(c.server.files_asked()) == 2 and c.server.api_asked() == 2
    a.leave()


def server_errors(c):
    c.server.codes = [503, 500, 403, 429]
    a = c.app()
    a.wait("card again .*HTTP 503")
    a.wait("card ready")
    a.leave()
    c.whole()


def rate_limit(c):
    """GitHub's 60 lists an hour are used up: said, and not asked again by itself"""
    c.server.api_code = 403
    a = c.app()
    a.wait("card nothing .*the last check failed.*60 lists an hour")
    time.sleep(1)
    assert c.server.api_asked() == 1
    c.server.api_code = 200
    a.say("check")
    a.wait("card ready")
    a.leave()


def odd_answers(c):
    for text in ("", "<html>Sign in</html>", "{}", "[{", "null"):
        c.server.api_text = text
        case_a = c.app()
        case_a.say("check")
        case_a.wait("card nothing .*could not be read")
        case_a.leave()
    c.server.api_text = None
    c.server.releases = [release(digest=None)]
    a = c.app()
    a.say("check")
    a.wait("card failed .*no SHA-256")
    a.wait("toast .*see Settings")
    a.leave()
    assert not c.server.files_asked()


def up_to_date(c):
    c.server.releases = [release("01.58"), release("01.9")]
    a = c.app()
    a.wait("card nothing .*up to date as of now")
    a.leave()
    assert not a.toasts() and c.files() == []


def installed(c):
    """v01.59 runs now: its part and what was known of it go"""
    c.server.cuts = [500_000] + [0] * 50
    a = c.app()
    a.wait("card again")
    a.leave()
    assert c.files() == [NAME + ".part"]
    b = c.app(version="01.59")
    b.wait("card nothing")
    time.sleep(0.5)
    b.leave()
    assert c.files() == []


def someone_elses_file(c):
    for data in (b"mine", OTHER):
        c.write(NAME, data)
        a = c.app()
        a.say("check")
        a.wait("card failed .*already has another")
        a.leave()
        assert c.files() == [NAME] and c.read() == data
    os.remove(c.path())
    a = c.app()
    a.say("download")
    a.wait("card ready")
    a.leave()
    c.whole()


def there_already(c):
    c.write(NAME, FILE)
    a = c.app()
    a.wait("card ready")
    a.leave()
    assert not c.server.files_asked()


def stop_too_late(c):
    """A package already there is read: there is no download to stop, and it isn't read from its start again"""
    data = random.Random(4).randbytes(200_000_000)
    c.server.releases = [release(data=data)]
    c.write(NAME, data)
    a = c.app()
    a.wait(r"card looking 0 [1-9]\d* \d+ 00")
    a.say("stop")
    a.wait("card ready")
    a.leave()
    read = [int(x.split()[3]) for x in a.lines if x.startswith("card looking")]
    assert read == sorted(read), read
    assert not c.server.files_asked() and "stopped" not in c.notes()


def program_while_reading(c):
    """A program starts as the part is read after a restart: the card still says how much is here"""
    c.server.data = random.Random(5).randbytes(210_000_000)
    c.server.releases = [release(data=c.server.data)]
    c.server.cuts = [200_000_000] + [0] * 100
    a = c.app()
    a.wait("card again", seconds=60)
    a.leave()
    b = c.app()
    b.wait(r"card looking 0 [1-9]\d* \d+ 01")
    b.say("program")
    b.wait(r"card waiting 0 200000000 .* 95% of .* here: waiting while a program runs")
    b.leave()


def deleted(c):
    """The user deleted the package: it isn't fetched again by itself"""
    a = c.app()
    a.wait("card ready")
    os.remove(c.path())
    a.wait("card found")
    time.sleep(0.5)
    assert len(c.server.files_asked()) == 1
    a.say("download")
    a.wait("card downloading|card ready", a.now())
    a.wait("card ready", a.now() - 1)
    a.leave()
    c.whole()


def program_runs(c):
    """A program starts: the download stops at once, goes on after it from where it was; no toast over it"""
    c.server.rate = 1_500_000
    a = c.app()
    a.wait(r"card downloading 0 [1-9]\d{5}")
    a.say("program")
    at = a.wait("card waiting .*waiting while a program runs", a.now())
    n, size = len(c.server.files_asked()), os.path.getsize(c.path(NAME + ".part"))
    toasts = len(a.toasts())
    time.sleep(1)
    assert len(c.server.files_asked()) == n and os.path.getsize(c.path(NAME + ".part")) == size and len(a.toasts()) == toasts
    c.server.rate = 0
    a.say("no program")
    a.wait("card ready", at)
    a.leave()
    c.whole()
    assert c.server.files_asked() == [None, f"bytes={size}-"]
    assert not any("looking" in x for x in a.lines), "the part was read again"


def program_first(c):
    """A program runs from the start: nothing is asked; Check now and Download now go through"""
    a = c.app(UPD_PROGRAM="1")
    time.sleep(1.5)
    assert not c.server.asked
    a.say("check")
    a.wait("card waiting")
    time.sleep(0.5)
    assert not c.server.files_asked() and not a.toasts()
    a.say("download")
    a.wait("card ready")
    time.sleep(0.3)
    assert not a.toasts()
    a.say("behind")
    a.wait("toast .*is in /data/pkg")
    a.leave()
    c.whole()


def stop(c):
    c.server.rate = 1_500_000
    a = c.app()
    a.wait(r"card downloading 0 [1-9]\d{5}")
    a.say("stop")
    a.wait("card stopped")
    n = len(c.server.files_asked())
    a.leave()
    b = c.app()
    b.wait(r"card stopped .*stopped at \d+%")
    time.sleep(1)
    assert len(c.server.files_asked()) == n
    c.server.rate = 0
    b.say("download")
    b.wait("card ready")
    b.leave()
    c.whole()


def switches(c):
    a = c.app(UPD_CHECK_OFF="1", UPD_DOWNLOAD_OFF="1")
    time.sleep(1.5)
    assert not c.server.asked
    a.say("check")
    a.wait("card found .*v01.59 is out")
    a.wait("toast .*see Settings > System > Updates")
    time.sleep(1)
    assert not c.server.files_asked()
    a.leave()
    c.server.rate = 1_500_000
    b = c.app(UPD_VERSION="01.58")
    b.wait(r"card downloading 0 [1-9]\d{5}")
    b.say("switches off")
    b.wait("card found")
    b.leave()


def no_version(c):
    """A build of one's own (00.00): only what is asked for"""
    a = c.app(version="00.00")
    time.sleep(1.5)
    assert not c.server.asked
    a.say("check")
    a.wait("card found")
    time.sleep(0.5)
    assert not c.server.files_asked()
    a.leave()


def no_space(c):
    a = c.app(UPD_RESERVE=str(10**17))
    a.wait("card failed .*Not enough space on /data: .* more must be free")
    a.wait("toast ")
    c.server.httpd.shutdown()
    c.server.httpd.server_close()
    a.say("check")  # (its reason comes before the download's, and stays while the next own checks fail)
    a.wait("card failed .*GitHub could not be reached")
    time.sleep(2)
    assert "GitHub could not be reached" in a.card(), a.card()
    a.leave()
    assert c.files() == [] and not c.server.files_asked()
    assert len(a.toasts()) == 1 and re.search(r"is out, but /data needs .* more free: see Settings", a.toasts()[0]), a.toasts()
    b = c.app(UPD_RESERVE=str(10**17))
    b.wait("card failed .*Not enough space")
    time.sleep(0.5)
    b.leave()
    assert not b.toasts()


def list_cut(c):
    """The list breaks off on its way: no answer of GitHub's, so asked again soon, and nothing said"""
    c.server.api_cuts = [0, 20, 100]
    a = c.app()
    a.wait("card ready")
    a.leave()
    assert c.server.api_asked() == 4 and not any("failed" in x for x in a.lines), a.lines


def no_network(c):
    c.server.httpd.shutdown()
    c.server.httpd.server_close()
    a = c.app()
    time.sleep(3)
    assert all(line.startswith("card nothing") and line.endswith("|") for line in a.lines), a.lines  # (no error, no toast)
    a.say("check")
    a.wait("card nothing .*GitHub could not be reached: is the PS4 connected")
    time.sleep(2)  # (own checks between: the reason stays)
    assert "GitHub could not be reached" in a.card(), a.card()
    a.leave()


def clock_set_back(c):
    c.set_notes(checked=int(time.time()) + 10**7, listed=1)
    a = c.app()
    a.wait("card ready")
    a.leave()


def checked_lately(c):
    c.set_notes(checked=int(time.time()) - 3600, listed=int(time.time()) - 3600)
    a = c.app()
    a.wait("card nothing .*up to date")
    time.sleep(1.5)
    a.leave()
    assert not c.server.asked


def leaving(c):
    """In the middle of a check that gets no answer, and of a download"""
    c.server.api_hangs = True
    a = c.app()
    a.wait("card nothing 1")
    time.sleep(0.3)
    a.leave(3)
    c.server.api_hangs = False
    for _ in range(5):
        c.server.rate = 300_000
        b = c.app()
        b.wait("card downloading 0 [1-9]")
        b.leave(3)


def removed(c):
    """All of WinePS4's files are to go: the part too, and nothing is written after it"""
    c.server.rate = 1_500_000
    a = c.app()
    a.wait(r"card downloading 0 [1-9]\d{5}")
    a.say("remove")
    end = time.monotonic() + 5
    while c.files() and time.monotonic() < end:
        time.sleep(0.05)
    assert c.files() == []
    shutil.rmtree(c.data)
    a.leave()
    assert not os.path.exists(c.data)


def certificate(c):
    """A certificate the list doesn't know: the PS4's date may be wrong"""
    if not shutil.which("openssl"):
        return "no openssl here"
    key, cert = os.path.join(c.folder, "key.pem"), os.path.join(c.folder, "cert.pem")
    for k, f, name in ((key, cert, "localhost"), (key + "2", cert + "2", "another")):
        subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", k, "-out", f, "-days", "2", "-subj", f"/CN={name}",
                        "-addext", "subjectAltName=IP:127.0.0.1"], check=True, capture_output=True, env=dict(os.environ, MSYS_NO_PATHCONV="1"))
    tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    tls.load_cert_chain(cert, key)
    c.server = Server(tls)
    c.ca = cert + "2"
    a = c.app()
    a.wait("card nothing .*certificate was refused: look whether the PS4's date")
    a.leave()
    assert not c.server.asked
    c.ca = cert
    b = c.app()
    b.wait("card ready")
    b.leave()
    c.whole()


CASES = [plain, told_first, told_once, cut, no_ranges, bad_ranges, no_length, restart, killed, damaged_part, part_too_long, part_whole, replaced, replaced_meanwhile,
         newer_yet, wrong_hash, wrong_size, not_found, server_errors, rate_limit, odd_answers, up_to_date, installed, someone_elses_file, there_already,
         stop_too_late, program_while_reading, deleted, program_runs, program_first, stop, switches, no_version, no_space, list_cut, no_network, clock_set_back, checked_lately, leaving, removed,
         certificate, cut_for_ever, no_ranges_for_ever]


def main():
    global PROGRAM
    ap = argparse.ArgumentParser()
    ap.add_argument("cases", nargs="*")
    ap.add_argument("--program")
    ap.add_argument("--sanitize", action="store_true")
    args = ap.parse_args()
    top = tempfile.mkdtemp(prefix="wineps4-updates-")
    PROGRAM = args.program
    if not PROGRAM:
        PROGRAM = os.path.join(top, "updates-net")
        flags = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] if args.sanitize else []
        subprocess.run([os.environ.get("CXX", "c++"), "-std=c++20", "-g", "-O1", "-Wall", "-Wextra", *flags,
                        os.path.join(ROOT, "tests", "updates-net.cpp"), "-o", PROGRAM, "-lcurl", "-lpthread"], check=True)
    failed = 0
    for case in CASES:
        if args.cases and case.__name__ not in args.cases:
            continue
        c = Case(tempfile.mkdtemp(dir=top))
        started = time.monotonic()
        try:
            note = case(c)
            print(f"ok    {case.__name__} ({time.monotonic() - started:.1f} s){': ' + note if note else ''}", flush=True)
        except Exception as e:
            failed += 1
            print(f"FAIL  {case.__name__}: {type(e).__name__}: {e}")
            for a in c.apps[-1:]:
                print("      " + "\n      ".join(a.lines[-12:] + a.log[-12:]), flush=True)
        for a in c.apps:
            if a.p.poll() is None:
                a.p.kill()
                a.p.wait()
    shutil.rmtree(top, ignore_errors=True)
    print(f"{failed} failed")
    return failed != 0


if __name__ == "__main__":
    sys.exit(main())
