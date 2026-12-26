#!/usr/bin/env bash
# WinePS4: the compiler's profile of the Vulkan driver, patches/mesa-radv.profdata, which build-mesa-gl.sh builds the PS4's
# driver with. Run in WSL after a change of the driver (Mesa's version, its patches); an older profile still works, changed
# functions are then compiled without one. No PS4 and no graphics card needed.
#
#   scripts/profile-mesa.sh [work folder]     (default ~/wineps4-build/profile-mesa, about 2 GB; may be deleted after,
#                                             with: git -C ~/wineps4-build/src/mesa-gl worktree prune)
#
# What it does: builds the same driver for the PC with counters in it, on Mesa's stand-in for the AMD kernel driver (nothing
# is drawn, everything the CPU does is done), and lets DXVK work on it in Wine:
#   1. two programs of many small draws (scripts/profile/drawbench9.c, drawbench11.c), shaders compiled from nothing
#   2. one of everything else a game does: uploads, copies, resolves, mipmaps, indirect draws, compute, geometry and
#      tessellation shaders, queries, deferred contexts (mixbench11.c)
#   3. a Vulkan program without DXVK (vksets.c): descriptor sets, render passes, secondary command buffers, draws in lists.
#      Direct3D 12, OpenGL and Vulkan games record this way, DXVK never does; what no program here runs is compiled for size
#   4. Wine's own Direct3D 8 and 9 tests, for the rest and for more shaders. Without a graphics card some of their checks
#      fail; only the work counts here. (The Direct3D 10 and 11 tests crash without one and then leave no counts.)
# The draws get many frames: shader compilation counts in billions, and what is far below it is not taken for hot.
# Needs: this repository's Mesa (see build-mesa-gl.sh), Wine's build folder (its tests), DXVK's DLLs, clang, mingw's gcc,
# Xvfb, the Vulkan loader, lavapipe's icd file, and in WINE_PC a Wine that draws on the PC: the PS4's is built without X11
# and Vulkan. Any 64-bit Wine of about the same version will do, or one from the PS4's source:
#   <source>/configure --enable-archs=x86_64 --disable-tests --with-x --with-vulkan --prefix=$HOME/wineps4-build/wine-pc
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
source "$HOME/ps4-kit/toolchain/env.sh"
export PATH="$PSB/host-tools/bin:$PSB/mesa-venv/bin:$PATH"
W="${1:-$HOME/wineps4-build/profile-mesa}"
MESA="${MESA_GL_SRC:-$HOME/wineps4-build/src/mesa-gl}"
WINE_BUILD="${WINE_BUILD:-$HOME/wine-ps4-build/build/wine-wow64}"
WINE="${WINE_PC:-$HOME/wineps4-build/wine-pc}"
DXVK="${DXVK_DIR:-$HOME/wineps4-build/dxvk-3.1.1}"
LVP="${LVP_ICD:-/usr/share/vulkan/icd.d/lvp_icd.json}"
OUT="${PROFILE_OUT:-$HERE/../patches/mesa-radv.profdata}"
DRM_PC="${DRM_PC:-$HOME/cemups4-build/host-radv/prefix/lib/x86_64-linux-gnu/pkgconfig}"   # libdrm_amdgpu.pc for the PC
need meson ninja Xvfb glslangValidator x86_64-w64-mingw32-gcc
for f in "$WINE/lib/wine/x86_64-unix/winex11.so" "$WINE/lib/wine/x86_64-unix/winevulkan.so" "$DXVK/x64/d3d11.dll" "$LVP" \
         "$WINE_BUILD/dlls/d3d9/tests/x86_64-windows/d3d9_test.exe" "$DRM_PC/libdrm_amdgpu.pc"; do
    [ -f "$f" ] || { echo "missing: $f (see the top of this script)" >&2; exit 1; }
done
mkdir -p "$W/counts" "$W/logs" "$W/layer" "$W/bin"

# --- the driver with counters ---
# the same patches, in the same order, as the PS4's build (its PATCHES and, where it has one, its LATER list)
patches=(); for p in $(sed -n '/^\(PATCHES\|LATER\)=(/,/)$/p' "$HERE/build-mesa-gl.sh" | grep -o 'mesa-ps4-[a-z0-9-]*\.patch'); do patches+=("$HERE/../patches/$p"); done
[ "${#patches[@]}" -gt 0 ] || { echo "no patches found in $HERE/build-mesa-gl.sh" >&2; exit 1; }
# other patches than last time: a new source tree and build (a profile of the old source would fit less of the new one)
stamp="$({ git -C "$MESA" rev-parse HEAD; cat "${patches[@]}" "$HERE/profile/mesa-host.patch"; } | sha1sum)"
if [ "$(cat "$W/.source" 2>/dev/null)" != "$stamp" ]; then
    git -C "$MESA" worktree remove --force "$W/mesa" 2>/dev/null || true
    rm -rf "$W/mesa" "$W/b" "$W/.source"
    git -C "$MESA" worktree add -f --detach "$W/mesa" HEAD > "$W/logs/worktree.log" 2>&1 || { cat "$W/logs/worktree.log" >&2; exit 1; }
    for p in "${patches[@]}"; do git -C "$W/mesa" apply "$p"; done
    # on the PC only: the PS4's branches in the files that record commands (or their counts would not fit the PS4's code),
    # and in the stand-in, buffers freed and mapped where a 32-bit program asked
    git -C "$W/mesa" apply "$HERE/profile/mesa-host.patch"
    echo "$stamp" > "$W/.source"
fi
(   export PKG_CONFIG_PATH="$DRM_PC"
    export CC="$PS4_CC" CXX="$PS4_CXX" AR="$PS4_AR" RANLIB="$PS4_RANLIB"
    f="-march=btver2 -mno-sse4a -g1 -fomit-frame-pointer -ffunction-sections -fdata-sections -funwind-tables -DAC_PS4_HOST_IDENTITY"
    f="$f -fprofile-generate=$W/counts -fprofile-update=atomic -mllvm -static-func-full-module-prefix=false"
    l="-fuse-ld=/usr/bin/ld.lld-$CLANG_VER -fprofile-generate"
    [ -f "$W/b/build.ninja" ] || meson setup "$W/b" "$W/mesa" -Dbuildtype=release -Db_ndebug=true -Dvulkan-drivers=amd \
        -Dgallium-drivers= -Dplatforms= -Dllvm=disabled -Damd-use-llvm=false -Dopengl=false -Dgles1=disabled \
        -Dgles2=disabled -Dglx=disabled -Degl=disabled -Dgbm=disabled -Dzstd=disabled -Dexpat=disabled \
        -Dxmlconfig=disabled -Dvalgrind=disabled -Dlibunwind=disabled -Dlmsensors=disabled -Dbuild-tests=false \
        -Dshader-cache=enabled -Dvulkan-layers= -Dtools=drm-shim -Dvideo-codecs= -Dspirv-tools=disabled \
        -Dperfetto=false -Dselinux=false -Dradv-build-id=00112233445566778899aabbccddeeff00112233 \
        -Dc_args="$f" -Dcpp_args="$f -stdlib=libc++" -Dc_link_args="$l" -Dcpp_link_args="$l -stdlib=libc++" > "$W/logs/setup.log"
    ninja -C "$W/b" -j"${JOBS:-8}" src/amd/vulkan/libvulkan_radeon.so src/amd/drm-shim/libamdgpu_noop_drm_shim.so > "$W/logs/build.log"
)

# --- the programs, the layer that answers for the missing graphics card (swapchain, waits, queries), a Wine prefix ---
x86_64-w64-mingw32-gcc -O2 -s -o "$W/bin/drawbench9.exe" "$HERE/profile/drawbench9.c" -ld3d9
for p in drawbench11 mixbench11; do x86_64-w64-mingw32-gcc -O2 -s -o "$W/bin/$p.exe" "$HERE/profile/$p.c" -ld3d11 -ldxgi -ldxguid -luuid; done
for s in vert frag; do glslangValidator -V --quiet --vn vksets_$s -o "$W/bin/vksets_$s.h" "$HERE/profile/vksets.$s"; done
"$PS4_CC" -O2 -I"$W/mesa/include" -I"$W/bin" -o "$W/bin/vksets" "$HERE/profile/vksets.c" -ldl
"$PS4_CXX" -O2 -shared -fPIC -I"$W/mesa/include" -o "$W/layer/liblayer.so" "$HERE/profile/nogpu-layer.cpp"
cat > "$W/layer/tl.json" <<EOT
{"file_format_version":"1.1.2","layer":{"name":"VK_LAYER_TEST_tl","type":"GLOBAL","library_path":"$W/layer/liblayer.so",
"api_version":"1.4.300","implementation_version":"1","description":"stands in for a graphics card",
"functions":{"vkGetInstanceProcAddr":"gs_GetInstanceProcAddr","vkGetDeviceProcAddr":"gs_GetDeviceProcAddr"}}}
EOT
echo "{\"file_format_version\":\"1.0.1\",\"ICD\":{\"library_path\":\"$W/b/src/amd/vulkan/libvulkan_radeon.so\",\"api_version\":\"1.4.0\"}}" > "$W/layer/icd.json"
export PATH="$WINE/bin:/usr/bin:/bin" WINEPREFIX="$W/pfx" WINEARCH=win64 WINEDEBUG=-all L="$W/logs" RADVNOOP=1 TLNULL=0
export VK_ICD_FILENAMES="$W/layer/icd.json:$LVP" VK_LAYER_PATH="$W/layer" VK_INSTANCE_LAYERS=VK_LAYER_TEST_tl
export AMDGPU_GPU_ID=bonaire MESA_SHADER_CACHE_DISABLE=true DXVK_FILTER_DEVICE_NAME=Liverpool DXVK_LOG_PATH=none DXVK_LOG_LEVEL=none
export WINEDLLOVERRIDES="winemenubuilder.exe,mscoree,mshtml=d" SHIM="$W/b/src/amd/drm-shim/libamdgpu_noop_drm_shim.so"
[ -f "$W/pfx/system.reg" ] || { unshare -rn wine wineboot -i > "$W/logs/wineboot.log" 2>&1; wineserver -w; }
cp "$DXVK"/x64/*.dll "$W/pfx/drive_c/windows/system32/"
export WINEDLLOVERRIDES="d3d8,d3d9,d3d10core,d3d11,dxgi=n;$WINEDLLOVERRIDES"
run() {   # run <log> <seconds> program args...: on a screen of its own, without the network
    local log="$W/logs/$1.txt" to="$2"; shift 2
    timeout -k 5 "$to" unshare -rnm sh -c 'ip link set lo up; mount -t tmpfs none /tmp/.X11-unix; rm -f /tmp/.X170-lock
        Xvfb :170 -screen 0 1024x768x24 -nolisten tcp > /dev/null 2>&1 & X=$!; sleep 1
        DISPLAY=:170 LD_PRELOAD="$SHIM" wine "$@"; wineserver -k; kill $X' sh "$@" > "$log" 2>&1 || true
}
rm -f "$W"/counts/*
for n in 500 3000; do run "draws9-$n" 300 "$W/bin/drawbench9.exe" 1500 $n; run "draws11-$n" 300 "$W/bin/drawbench11.exe" 1500 $n; done
run mix 300 "$W/bin/mixbench11.exe" 300 20; tail -1 "$W/logs/mix.txt"
for n in 200 3000; do LD_PRELOAD="$SHIM" timeout 300 "$W/bin/vksets" "$W/b/src/amd/vulkan/libvulkan_radeon.so" 1000 $n | tail -1; done
for t in d3d9:visual d3d9:stateblock d3d8:visual; do
    run "test-${t/:/-}" 900 "$WINE_BUILD/dlls/${t%:*}/tests/x86_64-windows/${t%:*}_test.exe" "${t#*:}"
    # (a test that crashes or is cut off leaves no counts: that is only less training)
    echo "$t: $(grep -aE 'tests executed' "$W/logs/test-${t/:/-}.txt" | tail -1 || true)"
done
"llvm-profdata-$CLANG_VER" merge -o "$W/new.profdata" "$W"/counts/*.profraw
for f in radv_CmdDrawIndexed radv_UpdateDescriptorSets; do   # DXVK's draws, and the program without DXVK
    n=$("llvm-profdata-$CLANG_VER" show --function=$f --counts "$W/new.profdata" | sed -n 's/.*Block counts: \[\(.*\)\].*/\1/p' | tr -d ' ' | tr ',' '\n' | sort -n | tail -1)
    [ "${n:-0}" -gt 100000 ] || { echo "the counts look wrong ($f: ${n:-none}), see $W/logs; $OUT is unchanged" >&2; exit 1; }
    echo "$f: its busiest code ran $n times"
done
mv "$W/new.profdata" "$OUT"
echo "$OUT: $(stat -c %s "$OUT") bytes"
