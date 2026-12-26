#!/usr/bin/env bash
# Package WinePS4: the eboot (app/build.sh), the host build's Windows DLLs and data, the prefix made
# by the host build (scripts/make-prefix.sh) and the test programs, as out/WinePS4-vXX.YY.pkg
# (title WINE00002). Run in WSL.
#   WINEPS4_VERSION=00.01 app/package.sh
#
# /app0/eboot.bin                      the launcher: starts /app0/wineps4.bin, the app (linked at
#                                      0x60000000, off 0x400000: see app/launcher/main.c)
# /app0/wine/lib/wine/x86_64-windows   Wine's 64-bit PE DLLs and programs (no import libraries)
# /app0/wine/lib/wine/i386-windows     its 32-bit ones (WoW64: 32-bit programs in the 64-bit process)
# /app0/wine/share/wine                nls files, wine.inf, fonts (Wine's and app/windows-fonts)
#   .../share/wine/mono, .../gecko      Wine Mono and wine-gecko, shared installs (scripts/fetch-addons.sh)
# /app0/wine/mono-support              Wine Mono's support package: keys and files the console adds to its prefix
# /app0/wine/media                     winegstreamer's registry keys (app/media, scripts/make-media-reg.sh), the same way
# /app0/tests                          the .NET, XNA and browser tests (tests/dotnet)
# /app0/tests/media                    the video test's videos (scripts/make-test-media.sh)
# /app0/wine/share/ca-certificates.crt the root certificates (crypt32)
# /app0/wine/gbe/x32, x64             gbe_fork's steam_api.dll and steam_api64.dll (scripts/build-gbe.ps1): the
#                                      Library's Start without Steam (shell/nosteam.cpp)
# /app0/wine/prefix                    the prefix without dosdevices/ and without system32's and
#                                      syswow64's copies of the DLLs above (system32-from-lib.txt lists
#                                      them as system32/<name> and syswow64/<name> with a checksum: the
#                                      console copies those that changed into its prefix at each start)
# /app0/wine/tricks.exe, tricks.txt    Library > Windows components: the installer and its list (app/tricks)
# /app0/wine/hello.exe                 the test program run when /data/WinePS4/run.txt is absent
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
source "$HOME/ps4-kit/toolchain/env.sh"
VERSION="${WINEPS4_VERSION:-00.00}"
B="${WINEPS4_BUILD_DIR:-$PSB/build/wineps4}"  # (WINEPS4_BUILD_DIR: a build of its own, e.g. from a git worktree)
HOSTWINE="${WINEPS4_HOSTWINE:-$HOME/wine-ps4-build/install/wine-wow64}"  # (WINEPS4_HOSTWINE: another install of the PE DLLs)
PREFIX="$HOME/wine-ps4-build/prefix-wow64"
[ -f "$B/wineps4_eboot/eboot.bin" ] || { echo "build first: app/build.sh all" >&2; exit 1; }
# (the eboot must be this version's: a failed build left v00.74's in place and the package said v00.75)
grep -q "^WINEPS4_VERSION:STRING=$VERSION\$" "$B/CMakeCache.txt" && [ "$B/wineps4_eboot/eboot.bin" -nt "$B/CMakeCache.txt" ] \
    || { echo "the built eboot isn't v$VERSION's: app/build.sh first (did it fail?)" >&2; exit 1; }
[ -f "$PREFIX/system.reg" ] || { echo "no prefix at $PREFIX" >&2; exit 1; }

# The Windows DLLs must be the ones of Wine's build beside the eboot (v01.58): winevulkan.dll, ntdll.dll and wow64.dll
# share structures with Wine's Unix side in the eboot, and one left from the last version crashes every program
if [ -z "${WINEPS4_HOSTWINE:-}" ] && [ -d "$HOME/wine-ps4-build/build/wine-wow64/dlls" ]; then
    stale=0
    for arch in x86_64-windows i386-windows; do
        for f in "$HOME"/wine-ps4-build/build/wine-wow64/{dlls,programs}/*/"$arch"/*; do
            installed="$HOSTWINE/lib/wine/$arch/${f##*/}"
            case "$f" in *.a) continue ;; esac
            [ -f "$installed" ] && ! cmp -s "$f" "$installed" && { echo "not installed since it was built: $arch/${f##*/}" >&2; stale=1; }
        done
    done
    [ $stale = 0 ] || { echo "install Wine's build first: the package would mix two versions of Wine" >&2; exit 1; }
fi

# Both images must have Wine's system call dispatcher at the same address: every process writes it into the page they
# share, and where the two differ the next game to start breaks explorer (v01.58 to v01.60)
dispatcher() { nm "$B/$1" | awk '$3 == "__wine_syscall_dispatcher" { print $1 }'; }
FULL_AT="$(dispatcher wineps4)"; LITE_AT="$(dispatcher wineps4lite)"
[ -n "$FULL_AT" ] && [ "$FULL_AT" = "$LITE_AT" ] \
    || { echo "the syscall dispatcher is at ${FULL_AT:-?} in wineps4, ${LITE_AT:-?} in wineps4lite: they must be the same" >&2; exit 1; }

STAGE="$B/stage"
rm -rf "$STAGE"
mkdir -p "$STAGE/sce_sys" "$STAGE/wine/lib/wine/x86_64-windows" "$STAGE/wine/lib/wine/i386-windows" "$STAGE/wine/share"
# eboot.bin: the launcher (app/launcher); wineps4.bin: the app, ET_SCE_EXEC at its link address
cp "$PSB/build/wineps4-launcher/wineps4_launcher_eboot/eboot.bin" "$STAGE/eboot.bin"
cp "$B/wineps4_eboot/eboot.bin" "$STAGE/wineps4.bin"
python3 "$ROOT/scripts/set-exec-type.py" "$STAGE/wineps4.bin"
# wineps4-lite.bin: the app without the GPU's driver, for Windows' background programs and launchers
# (port/ps4_spawn_desk.c, program_image_file); at the same address
[ -f "$B/wineps4lite_eboot/eboot.bin" ] || { echo "build first: app/build.sh all (wineps4lite)" >&2; exit 1; }
cp "$B/wineps4lite_eboot/eboot.bin" "$STAGE/wineps4-lite.bin"
python3 "$ROOT/scripts/set-exec-type.py" "$STAGE/wineps4-lite.bin"
cp "$ROOT/app/sce_sys/icon0.png" "$STAGE/sce_sys/"
rsync -a --exclude '*.a' "$HOSTWINE/lib/wine/x86_64-windows/" "$STAGE/wine/lib/wine/x86_64-windows/"
rsync -a --exclude '*.a' "$HOSTWINE/lib/wine/i386-windows/" "$STAGE/wine/lib/wine/i386-windows/"
rsync -a "$HOSTWINE/share/wine" "$STAGE/wine/share/"
# Arial, Times New Roman and Courier New for Windows programs: Liberation 2 (metric-compatible, SIL
# OFL 1.1, Ubuntu's fonts-liberation), beside Wine's own fonts so win32u lists them in the registry,
# where DirectWrite looks; the names map to them in user.reg (port/ps4_main.c)
cp "$ROOT"/app/windows-fonts/*.ttf "$STAGE/wine/share/wine/fonts/"
cp "$ROOT/app/windows-fonts/LICENSE-Liberation.txt" "$STAGE/wine/share/"
# DXVK (Direct3D 8-11 on Vulkan, zlib licence): the official 3.1.1 release's DLLs, put in the prefix's
# system32 (x64) and syswow64 (x32) at the app's start (port/ps4_main.c install_dxvk)
DXVK="$HOME/wineps4-build/dxvk-3.1.1"
[ -f "$DXVK/x64/d3d11.dll" ] || { echo "no DXVK at $DXVK (github.com/doitsujin/dxvk releases, v3.1.1)" >&2; exit 1; }
mkdir -p "$STAGE/wine/dxvk"
cp -r "$DXVK/x64" "$DXVK/x32" "$STAGE/wine/dxvk/"
printf 'DXVK 3.1.1, https://github.com/doitsujin/dxvk (zlib/libpng licence), its release build unchanged.\n' > "$STAGE/wine/dxvk/README.txt"
# gbe_fork's steam_api DLLs (LGPL-3.0, built from its source by scripts/build-gbe.ps1 on the PC, never in git):
# the Library's Start without Steam copies them for one game (shell/nosteam.cpp). Without them the package
# still builds, and Settings > Apps says Start without Steam isn't in it. (WINEPS4_GBE: another folder)
GBE="${WINEPS4_GBE:-$ROOT/deps/gbe-out}"
if [ -f "$GBE/x32/steam_api.dll" ] && [ -f "$GBE/x64/steam_api64.dll" ]; then
    mkdir -p "$STAGE/wine/gbe/x32" "$STAGE/wine/gbe/x64"
    cp "$GBE/x32/steam_api.dll" "$STAGE/wine/gbe/x32/"
    cp "$GBE/x64/steam_api64.dll" "$STAGE/wine/gbe/x64/"
    cp "$GBE/LICENSE.txt" "$GBE/README.txt" "$STAGE/wine/gbe/"
else
    echo "warning: no gbe_fork in $GBE (scripts/build-gbe.ps1): the package has no Start without Steam" >&2
fi
# Wine Mono (.NET programs, XNA games through its FNA) and wine-gecko (MSHTML: programs' web views), WineHQ's
# releases for this Wine (scripts/fetch-addons.sh), as shared installs where Wine looks first: WINEDATADIR's
# mono/wine-mono-<version> and gecko/wine-gecko-<version>-<x86|x86_64> (/app0/wine/share/wine). Nothing is
# installed into the prefix but the support package's keys and files (mono-support/, port/ps4_main.c
# add_registry_keys). Left out: Mono's reference assemblies for compilers (lib/mono/*-api, 90 MiB).
ADDONS="$HOME/wineps4-build/addons"
MONO_VERSION=10.4.1
GECKO_VERSION=2.47.4
for d in "wine-mono-$MONO_VERSION" "wine-gecko-$GECKO_VERSION-x86" "wine-gecko-$GECKO_VERSION-x86_64" "mono-support-$MONO_VERSION"; do
    [ -d "$ADDONS/$d" ] || { echo "no $ADDONS/$d: run scripts/fetch-addons.sh" >&2; exit 1; }
done
mkdir -p "$STAGE/wine/share/wine/mono" "$STAGE/wine/share/wine/gecko"
rsync -a --exclude 'lib/mono/*-api' "$ADDONS/wine-mono-$MONO_VERSION" "$STAGE/wine/share/wine/mono/"
rsync -a "$ADDONS/wine-gecko-$GECKO_VERSION-x86" "$ADDONS/wine-gecko-$GECKO_VERSION-x86_64" "$STAGE/wine/share/wine/gecko/"
rsync -a "$ADDONS/mono-support-$MONO_VERSION/" "$STAGE/wine/mono-support/"
# winegstreamer's classes and DirectShow splitter (games' videos, v01.24), added to the console's prefix as
# Mono's keys are (port/ps4_main.c add_registry_keys)
mkdir -p "$STAGE/wine/media"
cp "$ROOT/app/media/system.reg" "$STAGE/wine/media/"
# the root certificates Windows programs trust (crypt32, Wine patch): Mozilla's list (Ubuntu's
# ca-certificates, MPL 2.0); the console has none of its own
cp "$ROOT/app/certs/ca-certificates.crt" "$STAGE/wine/share/ca-certificates.crt"
rsync -a --exclude dosdevices "$PREFIX/" "$STAGE/wine/prefix/"
# The building PC's name out of the registry (ComputerName, Hostname, USERDOMAIN, LOGONSERVER): the console writes its own
# at the first start (WINEPS4_HOSTNAME)
PCNAME="$(sed -n 's/^"ComputerName"="\([^"]*\)"$/\1/p' "$PREFIX/system.reg" | head -1)"
for name in "$PCNAME" "$(hostname)"; do
    [ -n "$name" ] && [ "$name" != PS4 ] || continue
    sed -i "s/$name/PS4/gI" "$STAGE"/wine/prefix/*.reg
done
if grep -qE 'DESKTOP-[A-Z0-9]{5,}' "$STAGE"/wine/prefix/*.reg; then
    echo "a PC's name is still in the packaged registry" >&2
    exit 1
fi

: > "$STAGE/wine/system32-from-lib.txt"
dedupe() {  # dedupe <prefix folder> <lib folder>: the prefix's copies of builtin DLLs, listed instead
    # Each line: <folder>/<name> <md5 of lib's file>. Wine's own copies are listed even when the PC's prefix holds
    # an older build of them (v00.98: the prefix made on 2026-10-31 kept dsound, kernelbase, msctf, windows.ui and
    # wmvcore from then, and the PS4 ran those: v00.97's Steam fix never reached it). The console copies a line
    # again whenever its checksum changes (port/ps4_main.c).
    local dir="$STAGE/wine/prefix/drive_c/windows/$1" lib="$STAGE/wine/lib/wine/$2" f name
    for f in "$dir"/*; do
        name="$(basename "$f")"
        [ -f "$f" ] && [ -f "$lib/$name" ] || continue
        if cmp -s "$f" "$lib/$name" || [ "$(dd if="$f" bs=1 skip=64 count=16 2>/dev/null)" = "Wine builtin DLL" ]; then
            echo "$1/$name $(md5sum < "$lib/$name" | cut -c1-32)" >> "$STAGE/wine/system32-from-lib.txt"
            rm "$f"
        fi
    done
}
dedupe system32 x86_64-windows
dedupe syswow64 i386-windows
# the shared code test's file (Settings > Diagnostics > Shared code test, port/ps4_wine_port.c): 8 MiB,
# mov eax, 42; ret on every 16 KiB page
python3 -c 'import sys; p = bytearray(8 << 20)
for o in range(0, 8 << 20, 16 << 10): p[o:o + 6] = bytes((0xb8, 0x2a, 0, 0, 0, 0xc3))
sys.stdout.buffer.write(p)' > "$STAGE/wine/codeprobe.bin"
# Library > Windows components (v01.47): tricks.exe (built here when missing or older than its source) and
# its list
if [ ! -f "$ROOT/app/tricks/tricks.exe" ] || [ "$ROOT/app/tricks/tricks.c" -nt "$ROOT/app/tricks/tricks.exe" ]; then
    bash "$ROOT/app/tricks/build.sh"
fi
cp "$ROOT/app/tricks/tricks.exe" "$ROOT/app/tricks/tricks.txt" "$STAGE/wine/"
cp "$ROOT/tests/hello.exe" "$STAGE/wine/hello.exe"
cp "$ROOT/tests/hello32.exe" "$STAGE/wine/hello32.exe"   # the 32-bit test (WoW64)
cp "$ROOT/tests/window.exe" "$STAGE/wine/window.exe"     # the window test (wineps4.drv)
cp "$ROOT/tests/https-test.exe" "$ROOT/tests/https-test32.exe" "$STAGE/wine/"  # the HTTPS test (Schannel, v01.21)
cp "$ROOT/tests/mediatest.exe" "$ROOT/tests/mediatest32.exe" "$STAGE/wine/"    # the video test (winegstreamer, v01.24)
# the .NET, XNA and browser tests (tests/dotnet/build.sh, tests/build.sh), in Files > This PS4 > WinePS4 (/app0) > tests
mkdir -p "$STAGE/tests"
cp "$ROOT"/tests/dotnet/*.exe "$ROOT/tests/dotnet/README.txt" "$ROOT/tests/browser.exe" "$STAGE/tests/"
# the video test's videos (never in git: scripts/make-test-media.sh makes them from a clip); the test says
# which it misses
MEDIA_TEST="${WINEPS4_MEDIA_TEST:-$HOME/wineps4-build/media-test}"
if [ -f "$MEDIA_TEST/test.mp4" ] && [ -f "$MEDIA_TEST/test.wmv" ] && [ -f "$MEDIA_TEST/test.h264" ]; then
    mkdir -p "$STAGE/tests/media"
    cp "$MEDIA_TEST/test.mp4" "$MEDIA_TEST/test.wmv" "$MEDIA_TEST/test.h264" "$STAGE/tests/media/"
else
    echo "warning: no test videos in $MEDIA_TEST (scripts/make-test-media.sh): the video test finds none" >&2
fi
mkdir -p "$STAGE/fonts"
cp "$ROOT"/app/fonts/* "$STAGE/fonts/"   # the desktop's (Roboto, OFL)
mkdir -p "$STAGE/wallpapers"
cp "$ROOT"/app/wallpapers/*.jpg "$STAGE/wallpapers/"   # the default photos (scripts/make-wallpapers.py)
echo "staged $(wc -l < "$STAGE/wine/system32-from-lib.txt") system32/syswow64 DLLs from lib, $(du -sh "$STAGE" | cut -f1) in all"

# 0x2: Cross confirms in system dialogs. Not 0x800000 ("supports NEO mode") any more (v01.52): it hands a PS4 Pro
# program the Pro's own GPU (4 shader engines, 36 CUs, its own setup registers), which the GPU driver doesn't
# describe (2 engines, 18 CUs: ac_ps4_info.h), and games hung it (NOTES.md v01.52). Without it a Pro gives the
# app a base PS4's GPU, and its faster CPU through the system's Boost Mode. WINEPS4_NEO=1: with it, for tests.
ATTRIBUTE=0x2
[ "${WINEPS4_NEO:-0}" = 1 ] && ATTRIBUTE=0x800002
PKG="$(NO_RIGHT_SPRX=1 SFO_ATTRIBUTE=$ATTRIBUTE bash "$PS4_KIT/scripts/make-pkg.sh" "$STAGE" WINE00002 "WinePS4" "$VERSION" WINEPS4 "$PSB/out" | tail -1)"
mkdir -p "$ROOT/out"
NAME="WinePS4-v$VERSION.pkg"
cp "$PKG" "$ROOT/out/$NAME"
# (the copy onto the Windows drive can fail partway with ENOMEM under WSL: v00.73's first was 1.15 of 1.58 GB)
[ "$(stat -c %s "$PKG")" = "$(stat -c %s "$ROOT/out/$NAME")" ] || { echo "the package's copy in out/ is short: copy $PKG again" >&2; exit 1; }
mkdir -p "$PSB/oelf"
cp "$B/wineps4_eboot/wineps4.oelf" "$PSB/oelf/wineps4-v$VERSION.oelf"
cp "$B/wineps4" "$PSB/oelf/wineps4-v$VERSION.elf"
ls -la "$ROOT/out/$NAME"
