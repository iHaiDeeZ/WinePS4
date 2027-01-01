#!/usr/bin/env bash
# deadentries.sh WINE_TREE PREFIX: tests/deadentries.c on Linux with the records the PS4's file system leaves of deleted files (v01.66).
set -eu
HERE="$(cd "$(dirname "$0")" && pwd)"; T="$(mktemp -d)"; mkdir "$T/w"
gcc -O1 -Wall -shared -fPIC -o "$T/dead.so" "$HERE/deadentries-preload.c" -ldl -lpthread
x86_64-w64-mingw32-gcc -O1 -Wall -o "$T/deadentries.exe" "$HERE/deadentries.c"
cd "$T/w"; r=0
WINEPREFIX="$2" "$1/bin/wineserver" -k || true; WINEPREFIX="$2" "$1/bin/wineserver" -w  # (one that runs already would not add the records)
printf "%s\t(none)\n" "$(pwd -P)/deadtest" > "$T/log"  # (and a record without a name, as a file system check leaves them)
WINEPREFIX="$2" WINEDEBUG=-all DEAD_ENTRIES_IN=/deadtest DEAD_ENTRIES_LOG="$T/log" LD_PRELOAD="$T/dead.so" "$1/bin/wine" "$T/deadentries.exe" || r=$?
n=$(grep -c "File " "$T/log" || true); [ "${n:-0}" -ge 40 ] || { echo "deadentries: FAILED: only ${n:-0} deleted files noted, so nothing was tested"; r=1; }
rm -rf "$T"; exit $r
