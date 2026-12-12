#!/usr/bin/env bash
# Builds tricks.exe, the Windows components installer (Library > Windows components): 64-bit, mingw, with
# Wine's own zlib for .zip files. Run in WSL; app/package.sh runs it when tricks.exe is missing or older.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ZLIB="${WINE_SRC:-$HOME/wine-ps4-build/src/wine}/libs/zlib"
OBJ="$(mktemp -d)"
trap 'rm -rf "$OBJ"' EXIT
for f in inflate inffast inftrees adler32 crc32 zutil; do
    x86_64-w64-mingw32-gcc -O2 -DFAR= -DZ_SOLO -I"$ZLIB" -c "$ZLIB/$f.c" -o "$OBJ/$f.o"
done
x86_64-w64-mingw32-gcc -O2 -Wall -Wextra -Wno-format-truncation -municode -mwindows -s -static-libgcc -DFAR= -DZ_SOLO -I"$ZLIB"     -o "$HERE/tricks.exe" "$HERE/tricks.c" "$OBJ"/*.o -lcabinet -lshell32 -ladvapi32
ls -la "$HERE/tricks.exe"
