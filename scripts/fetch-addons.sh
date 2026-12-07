#!/usr/bin/env bash
# Fetch Wine's .NET and HTML add-ons for the package: Wine Mono (the .NET Framework: .NET programs,
# XNA games, WinForms/WPF launchers) and wine-gecko (MSHTML: programs' web views, iexplore, hh). The
# versions are the ones the Wine tree asks for (dlls/mscoree/mscoree_private.h WINE_MONO_VERSION,
# dlls/appwiz.cpl/addons.c GECKO_VERSION); WineHQ's shared-install tarballs, unpacked under
# ~/wineps4-build/addons, where app/package.sh takes them (share/wine/mono, share/wine/gecko: Wine
# finds them through WINEDATADIR, nothing is installed into the prefix). Run in WSL; downloads only
# what is missing. Never commit these files.
#   scripts/fetch-addons.sh
set -euo pipefail
MONO=10.4.1
GECKO=2.47.4
DIR="$HOME/wineps4-build/addons"
DL="$DIR/dl"
# SHA-256 of WineHQ's files as first fetched (2026-12-08; WineHQ publishes no checksum files)
declare -A SHA=(
    [wine-mono-$MONO-x86.tar.xz]=a16606ef0724202e6a6848ece6e0cbba64d11e2f11aefe744af1d93c6d9f99bb
    [wine-gecko-$GECKO-x86.tar.xz]=2cfc8d5c948602e21eff8a78613e1826f2d033df9672cace87fed56e8310afb6
    [wine-gecko-$GECKO-x86_64.tar.xz]=fd88fc7e537d058d7a8abf0c1ebc90c574892a466de86706a26d254710a82814
)
URL=(
    "https://dl.winehq.org/wine/wine-mono/$MONO/wine-mono-$MONO-x86.tar.xz"
    "https://dl.winehq.org/wine/wine-gecko/$GECKO/wine-gecko-$GECKO-x86.tar.xz"
    "https://dl.winehq.org/wine/wine-gecko/$GECKO/wine-gecko-$GECKO-x86_64.tar.xz"
)
mkdir -p "$DL"
for u in "${URL[@]}"; do
    f="$(basename "$u")"
    if [ ! -f "$DL/$f" ]; then
        echo "fetching $u"
        curl -fL --proto '=https' -o "$DL/$f.part" "$u"
        mv "$DL/$f.part" "$DL/$f"
    fi
    sum="$(sha256sum "$DL/$f" | cut -d' ' -f1)"
    [ "$sum" = "${SHA[$f]}" ] || { echo "$f: SHA-256 $sum, expected ${SHA[$f]}" >&2; exit 1; }
done
# unpacked once: wine-mono-$MONO/, wine-gecko-$GECKO-x86/, wine-gecko-$GECKO-x86_64/
for d in "wine-mono-$MONO:wine-mono-$MONO-x86.tar.xz" "wine-gecko-$GECKO-x86:wine-gecko-$GECKO-x86.tar.xz" \
         "wine-gecko-$GECKO-x86_64:wine-gecko-$GECKO-x86_64.tar.xz"; do
    name="${d%%:*}" tarball="${d#*:}"
    [ -d "$DIR/$name" ] && continue
    rm -rf "$DIR/.unpack"
    mkdir -p "$DIR/.unpack"
    tar -xJf "$DL/$tarball" -C "$DIR/.unpack" --no-same-owner
    [ -d "$DIR/.unpack/$name" ] || { echo "$tarball has no $name/" >&2; exit 1; }
    mv "$DIR/.unpack/$name" "$DIR/$name"
    rm -rf "$DIR/.unpack"
done

# Wine Mono's support package (support/winemono-support.msi: the keys installers, launchers and Steam's
# redistributable checks look for, as "NET Framework Setup\NDP\v4\Full" and XNA 4.0's, and the Framework
# folders with machine.config and fake DLLs), as the console takes it: run once here on a copy of the PC's
# prefix (scripts never run it on the console), the files it added (drive_c/) and the system.reg keys it added
# or changed (system.reg, scripts/reg-delta.py), led by a key that names this version: the console appends
# them to its prefix's system.reg when that key is missing (port/ps4_main.c add_registry_keys).
SUP="$DIR/mono-support-$MONO"
PREFIX="$HOME/wine-ps4-build/prefix-wow64"
WINE="$HOME/wine-ps4-build/install/wine-wow64/bin"
if [ ! -f "$SUP/system.reg" ]; then
    HERE="$(cd "$(dirname "$0")" && pwd)"
    tmp="$DIR/.prefix"
    rm -rf "$tmp" "$SUP"
    cp -a "$PREFIX" "$tmp"
    echo disable > "$tmp/.update-timestamp"   # (no wine.inf run: only the MSI's own changes)
    msi="Z:$(echo "$DIR/wine-mono-$MONO/support/winemono-support.msi" | tr / '\\')"
    WINEPREFIX="$tmp" WINEDEBUG=-all DISPLAY= WAYLAND_DISPLAY= "$WINE/wine" msiexec /i "$msi" /qn
    WINEPREFIX="$tmp" "$WINE/wineserver" -w
    mkdir -p "$SUP/drive_c"
    rsync -a --compare-dest="$PREFIX/drive_c/" "$tmp/drive_c/" "$SUP/drive_c/"
    find "$SUP/drive_c" -depth -type d -empty -delete
    # (System\ is the PC's devices, which its Wine set up while it ran)
    python3 -I "$HERE/reg-delta.py" "$PREFIX/system.reg" "$tmp/system.reg" 'System\\' > "$SUP/delta.reg"
    for f in user.reg userdef.reg; do
        [ "$(python3 -I "$HERE/reg-delta.py" "$PREFIX/$f" "$tmp/$f" 2>&1 >/dev/null)" = "0 keys" ] ||
            { echo "the support MSI changed $f too: not handled" >&2; exit 1; }
    done
    MARK="$(printf '[Software\\\\Wine\\\\WinePS4\\\\MonoSupport\\\\%s] %s\n"Version"="%s"\n' "$MONO" "$(date +%s)" "$MONO")" \
        awk '!done && /^\[/ { print ENVIRON["MARK"]; print ""; done = 1 } { print }' "$SUP/delta.reg" > "$SUP/system.reg"
    rm -f "$SUP/delta.reg"
    rm -rf "$tmp"
fi
du -sh "$DIR/wine-mono-$MONO" "$DIR/wine-gecko-$GECKO-x86" "$DIR/wine-gecko-$GECKO-x86_64" "$SUP"
echo "$(grep -c '^\[' "$SUP/system.reg") keys, $(find "$SUP/drive_c" -type f | wc -l) files in $SUP"
