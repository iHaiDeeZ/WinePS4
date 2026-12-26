"""The GPU hang trace writes no file while the GPU runs, and its report has what the flight recorder's files gave (v01.58).
Run in WSL: python3 tests/gpu-recorder.py [Mesa tree] [an ac_ps4_drm.c from before, to compare]"""
import os
import pathlib
import re
import struct
import subprocess
import sys
import tempfile

HOME = pathlib.Path.home()
TESTS = pathlib.Path(__file__).resolve().parent
MESA = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else HOME / "wineps4-build/src/mesa-gl"
OLD = pathlib.Path(sys.argv[2]).resolve() if len(sys.argv) > 2 else None
MADE = HOME / "wineps4-build/build/mesa-gl/src"  # (headers Mesa's build makes)
DRM = HOME / "ps4kit-build/src/libdrm"


def build(exe, source, *more):
    inc = [MESA / "src/amd/common", MESA / "include", MESA / "src", MESA / "src/amd", MESA / "src/util", MADE / "amd/common",
           MADE, MADE / "util", MADE / "compiler", DRM, DRM / "include/drm", DRM / "amdgpu"]
    subprocess.run(["clang", "-O2", "-g", "-std=gnu11", "-w", "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections",
                    "-D_GNU_SOURCE", "-D__PS4__", "-DHAVE_PTHREAD", "-DHAVE_STRUCT_TIMESPEC", "-DHAVE_ENDIAN_H", "-DADDR_FASTCALL=",
                    "-DUSE_GCC_ATOMIC_BUILTINS", "-DHAVE___BUILTIN_FFS", "-DHAVE___BUILTIN_FFSLL", "-DPACKAGE_VERSION=\"\"",
                    f'-DSOURCE="{source}"', *more, *[f"-I{i}" for i in inc], TESTS / "gpu-recorder.c",
                    *[MESA / "src" / f for f in ("amd/common/ac_parse_ib.c", "amd/common/ac_debug.c", "util/memstream.c")], "-pthread", "-lm", "-o", exe], check=True)


def run(exe, folder, *args, **env):
    folder.mkdir()
    (folder / "gpu").mkdir()
    clean = {k: v for k, v in os.environ.items() if not k.startswith("RADV_")}
    out = subprocess.run([exe, folder, *map(str, args)], env={**clean, **env}, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                         text=True, check=True).stdout
    m = re.search(r"marks (\d) recorder (\d)\neach ([\d.]+) us opens ([\d.]+) writes ([\d.]+) KiB ([\d.]+)", out)
    files = {p.name: p.read_bytes() for p in (folder / "gpu/flight").glob("*")} if (folder / "gpu/flight").is_dir() else {}
    return [int(m[1]), int(m[2])], [float(m[i]) for i in range(3, 7)], files, folder / "gpu/gpu-hang.txt"


def named(text):
    """what the report's top says: the id, its submission, the how manyth mark with that id; None: no mark of the hung one"""
    m = re.search(r"the last mark the GPU wrote: trace id (\d+) at 0x\w+ in submission (\d+), the (\d+)\.", text)
    assert m or "the GPU wrote no mark of submission 100: it stopped before its first one" in text
    return tuple(map(int, m.groups())) if m else None


def records(data, magic, form, size):
    at, out = 0, []
    while at < len(data):
        r = struct.unpack_from(form, data, at)
        assert r[0] == magic
        out.append((r, data[at + struct.calcsize(form):][:size(r)]))
        at += struct.calcsize(form) + size(r)
    return out


with tempfile.TemporaryDirectory() as tmp:
    tmp = pathlib.Path(tmp)
    new = MESA.resolve() / "src/amd/common/ac_ps4_drm.c"
    build(tmp / "wine", new, "-DWATCH")
    build(tmp / "kit", new)

    # what is on: RADV_PS4_TRACE, RADV_PS4_FLIGHT -> marks, recorder; in WinePS4 (it watches for a hang), in the kit's other ports
    n = 0
    for trace, flight, wine, kit in [(None, None, [0, 0], [0, 0]), ("", "", [0, 0], [0, 0]), ("0", None, [0, 0], [0, 0]),
                                     ("1", None, [1, 0], [1, 1]), ("1", "0", [1, 0], [1, 0]), ("1", "", [1, 0], [1, 1]),
                                     (None, "1", [1, 1], [1, 1]), ("1", "1", [1, 1], [1, 1]), ("0", "1", [1, 1], [1, 1])]:
        env = {k: v for k, v in (("RADV_PS4_TRACE", trace), ("RADV_PS4_FLIGHT", flight)) if v is not None}
        for exe, want in (("wine", wine), ("kit", kit)):
            n += 1
            on, (_, opens, writes, _), files, _ = run(tmp / exe, tmp / f"d{n}", 60, **env)
            assert on == want, (exe, env, on, want)
            assert (opens > 0) == (writes > 0) == bool(files) == bool(want[1]), (exe, env, opens, writes, list(files))
    print("what is on for each value: ok; no file opened or written at a submission without the recorder")

    def line(name, r):
        us, opens, writes, kib = r[1]
        print(f"{name:34} {us:8.1f} us a submission, {opens:.0f} files opened, {writes:.0f} writes, {kib:.0f} KiB")

    line("no switch", run(tmp / "wine", tmp / "t0", 440))
    line("RADV_PS4_TRACE=1", run(tmp / "wine", tmp / "t1", 440, RADV_PS4_TRACE="1"))
    line("RADV_PS4_FLIGHT=1", run(tmp / "wine", tmp / "t2", 440, RADV_PS4_FLIGHT="1"))
    if OLD:
        build(tmp / "old", OLD, "-DWATCH", "-DOLD")
        line("before, RADV_PS4_TRACE=1", run(tmp / "old", tmp / "t3", 440, RADV_PS4_TRACE="1"))

    # a hang at submission 100 after draw 77, 46 submitted behind it (as USM did): found by the watch
    _, _, files, report = run(tmp / "wine", tmp / "h1", 146, 100, RADV_PS4_TRACE="1")
    text = report.read_text(errors="replace")
    assert "waiting for 100, GPU completed 99" in text and named(text) == (77, 100, 1)
    assert re.search(r"<- 0x4c, memory 0x4d done\n", text) and re.search(r"<- 0x4d, memory 0x4d done <== the last\n", text)
    assert re.search(r"<- 0x4e, memory 0x4d NOT DONE\n", text)
    assert sorted(files) == ["code.bin", "ib-4.bin", "ib-5.bin", "mem-4.bin", "mem-5.bin", "progress.log"], sorted(files)
    ib = records(files["ib-4.bin"], 0x43524249, "<IIQQII", lambda r: r[4] * 4)
    assert ib[0][0][2] == 100 and max(len(d) for _, d in ib) == 36864
    mem = records(files["mem-4.bin"], 0x4D454D44, "<IIQ", lambda r: r[1])
    code = records(files["code.bin"], 0x4D454D44, "<IIQ", lambda r: r[1])
    assert len(mem) >= 320 and len(code) == 40 and code[2][1] == bytes([3]) * 16384
    log = files["progress.log"].decode().splitlines()
    assert log[0].startswith("M bo 1 va 0x4300000000") and log[-1].endswith("submitted 146 trace 77"), log
    # the recorder's own files of the same hang hold the same
    _, _, files2, _ = run(tmp / "wine", tmp / "h2", 146, 100, RADV_PS4_FLIGHT="1")
    assert files2["ib-4.bin"] == files["ib-4.bin"] and files2["mem-4.bin"] == files["mem-4.bin"] and files2["code.bin"] == files["code.bin"]
    # without a switch: the report alone
    _, _, files3, report3 = run(tmp / "wine", tmp / "h3", 146, 100)
    assert not files3 and " mark" not in report3.read_text(errors="replace") and "Trace point ID: 77" in report3.read_text(errors="replace")
    print("a hang with the trace: the report names draw 77, and the hung submission's files are the recorder's own, byte for byte")

    def hang(how, submissions=146):
        _, _, files, report = run(tmp / "wine", tmp / f"h-{how}", submissions, 100, how, RADV_PS4_TRACE="1")
        return report.read_text(errors="replace"), files

    # each command buffer's ids start at 1: draw 77 of the third of three chained ones, behind 10 other streams
    text, files = hang("chained")
    assert named(text) == (77, 100, 2), named(text)  # (the second has 50 draws)
    assert len(records(files["ib-4.bin"], 0x43524249, "<IIQQII", lambda r: r[4] * 4)) == 13
    at = int(re.search(r"trace id 77 at (0x\w+)", text)[1], 16)
    assert 0x4300000000 + (19 << 20) <= at < 0x4300000000 + (19 << 20) + 16384
    assert len(re.findall("<== the last", text)) == 1
    # it stopped before its first draw: the mark in memory is an earlier submission's (Granny Remake's: 28, with 6 draws)
    text, files = hang("earlier")
    assert named(text) is None and "ib-4.bin" in files and not re.search(r"<- 0x\w+, memory 0x1c done", text)
    # marks written as draws are reached: the front end is in the next submission, past all of the hung one's
    text, files = hang("next")
    assert named(text) == (77, 101, 1) and "ib-5.bin" in files
    walk = text[text.index("execution check"):text.index("decoded command buffers")]
    assert len(re.findall(r"<- 0x\w+, memory 0x4d done", walk)) == 320, walk[:3000]
    # a report of a wait that took long came first, a thread holds the device's lock, a second device came and went
    for how in ("waited", "held", "device"):
        text, files = hang(how)
        assert "waiting for 100, GPU completed 99" in text and named(text) == (77, 100, 1), how
        assert "decoded command buffers" in text and {"ib-4.bin", "mem-4.bin", "code.bin"} <= set(files), how
    print("chained command buffers, a hang before the first draw, a false report first, the lock held, a second device: ok")
    if OLD:
        _, _, _, before = run(tmp / "old", tmp / "h4", 146, 100, RADV_PS4_TRACE="1")
        assert "execution check" not in before.read_text(errors="replace")
        _, _, _, before = run(tmp / "old", tmp / "h5", 110, 100, RADV_PS4_TRACE="1")
        assert "execution check" in before.read_text(errors="replace")
        print("before: with 46 submissions behind the hung one its report was the first line alone (with 10: whole)")
print("gpu recorder: ok")
