#!/usr/bin/env bash
# The registry keys winegstreamer's registration writes (its classes, the DirectShow splitter it adds),
# as the console takes them: regsvr32 run once here, 64- and 32-bit, on a copy of the PC's prefix, and
# the system.reg keys it added or changed (scripts/reg-delta.py), led by a key that names this list. The
# console appends them to its prefix's system.reg when that key is missing (port/ps4_main.c
# add_registry_keys), as Wine Mono's (scripts/fetch-addons.sh). Writes app/media/system.reg. Run in WSL
# after winegstreamer.dll is in ~/wine-ps4-build/install/wine-wow64 (NOTES.md, game videos).
#   scripts/make-media-reg.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
PREFIX="$HOME/wine-ps4-build/prefix-wow64"
WINE="$HOME/wine-ps4-build/install/wine-wow64/bin"
OUT="$ROOT/app/media"
VERSION=1   # (a new number makes consoles add the keys again)
LIB="$WINE/../lib/wine"
[ -f "$LIB/x86_64-windows/winegstreamer.dll" ] && [ -f "$LIB/i386-windows/winegstreamer.dll" ] ||
    { echo "no winegstreamer.dll in $LIB: build it first (NOTES.md)" >&2; exit 1; }
# Wine loads a builtin DLL only through its copy in the prefix's system32/syswow64 once the prefix is
# made (dlls/ntdll/loader.c find_builtin_without_file), and the PC's prefix was made without winegstreamer:
# its copies, as wineboot puts them there (app/package.sh lists them in system32-from-lib.txt, and the
# console copies them into its prefix)
cp "$LIB/x86_64-windows/winegstreamer.dll" "$PREFIX/drive_c/windows/system32/winegstreamer.dll"
cp "$LIB/i386-windows/winegstreamer.dll" "$PREFIX/drive_c/windows/syswow64/winegstreamer.dll"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
cp -a "$PREFIX" "$tmp/prefix"
echo disable > "$tmp/prefix/.update-timestamp"   # (no wine.inf run: only the registration's own changes)
export WINEPREFIX="$tmp/prefix" WINEDEBUG=-all DISPLAY= WAYLAND_DISPLAY=
"$WINE/wine" 'C:\windows\system32\regsvr32.exe' /s winegstreamer.dll
"$WINE/wine" 'C:\windows\syswow64\regsvr32.exe' /s winegstreamer.dll
"$WINE/wineserver" -w
for f in user.reg userdef.reg; do
    [ "$(python3 -I "$HERE/reg-delta.py" "$PREFIX/$f" "$tmp/prefix/$f" 2>&1 >/dev/null)" = "0 keys" ] ||
        { echo "the registration changed $f too: not handled" >&2; exit 1; }
done
python3 -I "$HERE/reg-delta.py" "$PREFIX/system.reg" "$tmp/prefix/system.reg" 'System\\' > "$tmp/delta.reg"
mkdir -p "$OUT"
MARK="$(printf '[Software\\\\Wine\\\\WinePS4\\\\Media\\\\%s] %s\n"Version"="%s"\n' "$VERSION" "$(date +%s)" "$VERSION")" \
    awk '!done && /^\[/ { print ENVIRON["MARK"]; print ""; done = 1 } { print }' "$tmp/delta.reg" > "$OUT/system.reg"
echo "$(grep -c '^\[' "$OUT/system.reg") keys in $OUT/system.reg"
