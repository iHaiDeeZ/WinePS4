#!/usr/bin/env bash
# Builds WinePS4's .NET tests (app/package.sh puts them in /app0/tests) with Windows' own C# compiler (.NET
# Framework 4's csc.exe, C# 5), called from WSL:
#   dotnet-console.exe / dotnet-console32.exe     the runtime and its JIT, 64- and 32-bit (Console.cs)
#   dotnet-winforms.exe                           a WinForms window with GDI+ drawing (WinForms.cs)
#   dotnet-webbrowser.exe / dotnet-webbrowser32   the WebBrowser control: MSHTML on wine-gecko (WebBrowser.cs)
#   xna.exe (32-bit, as XNA 4 games are), its copies xna-d3d11/-vulkan/-opengl.exe (FNA3D's driver by name)
#   and xna64.exe                                 a small XNA 4 game (Xna.cs)
# The XNA test is built against Wine Mono's FNA (WineMono.FNA.dll, scripts/fetch-addons.sh); it checks XNA's
# own assembly names itself when it starts. Run in WSL.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
CSC=/mnt/c/Windows/Microsoft.NET/Framework64/v4.0.30319/csc.exe
MONO="$HOME/wineps4-build/addons/wine-mono-10.4.1"
[ -x "$CSC" ] || { echo "no $CSC (Windows' .NET Framework 4)" >&2; exit 1; }
[ -d "$MONO" ] || { echo "no $MONO: scripts/fetch-addons.sh" >&2; exit 1; }
cd "$HERE"
csc() { "$CSC" /nologo /optimize+ "$@"; }

csc /unsafe /platform:anycpu /target:exe /out:dotnet-console.exe Console.cs TestLog.cs
csc /unsafe /platform:x86 /target:exe /out:dotnet-console32.exe Console.cs TestLog.cs
csc /platform:anycpu /target:winexe /out:dotnet-winforms.exe WinForms.cs TestLog.cs
csc /platform:anycpu /target:winexe /out:dotnet-webbrowser.exe WebBrowser.cs TestLog.cs
csc /platform:x86 /target:winexe /out:dotnet-webbrowser32.exe WebBrowser.cs TestLog.cs

# (a reference only: Wine Mono's GAC has it on the console)
mkdir -p obj
cp "$MONO"/lib/mono/gac/WineMono.FNA/*/WineMono.FNA.dll obj/
csc /platform:x86 /target:winexe /out:xna.exe /r:obj\\WineMono.FNA.dll Xna.cs TestLog.cs
csc /platform:anycpu /target:winexe /out:xna64.exe /r:obj\\WineMono.FNA.dll Xna.cs TestLog.cs
for d in d3d11 vulkan opengl; do cp xna.exe "xna-$d.exe"; done
rm -rf obj
ls -la *.exe
