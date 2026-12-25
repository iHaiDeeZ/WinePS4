#!/usr/bin/env bash
# Builds the Windows test programs: hello.exe (64-bit, mingw), window.exe (64-bit, a window) and hello32.exe (32-bit, with the
# WoW64 host build's winegcc and clang: there is no 32-bit mingw here). Run in WSL.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
x86_64-w64-mingw32-gcc -O1 -Wall -o "$HERE/hello.exe" "$HERE/hello.c"
"$HOME/wine-ps4-build/install/wine-wow64/bin/winegcc" -b i686-windows -mconsole -o "$HERE/hello32.exe" "$HERE/hello.c"
# the window test: a GUI program (wineps4.drv)
x86_64-w64-mingw32-gcc -O1 -Wall -municode -mwindows -o "$HERE/window.exe" "$HERE/window.c" -lgdi32 -luser32
x86_64-w64-mingw32-gcc -O1 -Wall -o "$HERE/wintest.exe" "$HERE/wintest.c" -lgdi32 -luser32
# the browser test: Internet Explorer's WebBrowser control hosted by ATL (Wine's MSHTML on wine-gecko)
x86_64-w64-mingw32-gcc -O1 -Wall -municode -mwindows -s -o "$HERE/browser.exe" "$HERE/browser.c" -lole32 -loleaut32 -luuid
# the HTTPS test (secur32's Schannel through WinHTTP and WinINet), 64-bit and its 32-bit twin
x86_64-w64-mingw32-gcc -O1 -Wall -o "$HERE/https-test.exe" "$HERE/https-test.c" "$HERE/https-winhttp.c" -lwinhttp -lwininet -luser32
"$HOME/wine-ps4-build/install/wine-wow64/bin/winegcc" -b i686-windows -mconsole -o "$HERE/https-test32.exe" \
    "$HERE/https-test.c" "$HERE/https-winhttp.c" -lwinhttp -lwininet -luser32
# the video test (Media Foundation, DirectShow: winegstreamer on FFmpeg, v01.24), 64-bit and its 32-bit twin
MEDIA_LIBS="-lmfplat -lmfreadwrite -lmfplay -lmfuuid -lstrmiids -lole32 -loleaut32 -luuid -lgdi32 -luser32"
x86_64-w64-mingw32-gcc -O1 -Wall -o "$HERE/mediatest.exe" "$HERE/mediatest.c" $MEDIA_LIBS
"$HOME/wine-ps4-build/install/wine-wow64/bin/winegcc" -b i686-windows -mconsole -o "$HERE/mediatest32.exe" \
    "$HERE/mediatest.c" $MEDIA_LIBS
# the fixes taken from newer Wine (v01.57), 64-bit and its 32-bit twin
x86_64-w64-mingw32-gcc -O1 -Wall -o "$HERE/winefixes.exe" "$HERE/winefixes.c" -lgdi32 -luser32
"$HOME/wine-ps4-build/install/wine-wow64/bin/winegcc" -b i686-windows -mconsole -o "$HERE/winefixes32.exe" \
    "$HERE/winefixes.c" -lgdi32 -luser32
ls -la "$HERE/hello.exe" "$HERE/hello32.exe" "$HERE/window.exe"
