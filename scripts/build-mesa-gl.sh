#!/usr/bin/env bash
# WinePS4: Mesa with OpenGL for Windows programs - EGL (surfaceless) + desktop OpenGL on Zink on the kit's RADV,
# all static. Run in WSL.
#
#   scripts/build-mesa-gl.sh [setup]
#
# Source: ~/wineps4-build/src/mesa-gl, a worktree of the kit's Mesa (~/ps4kit-build/src/mesa) on branch
# wineps4-gl: the kit's ps4-kit branch (RADV with every PS4 fix, tessellation included), OrbisWeb's Zink commits
# (from Etterna and the OpenCE Halo port: Zink's Vulkan entry, a headless kopper surface, glthread cores, the tc
# fence-lock leak) and OrbisWeb's static EGL changes (surfaceless EGL probes Zink when the PS4 has no DRM device,
# one RADV device per process, Zink's use-after-free guards, Mesa's threads' stacks).
#   git -C ~/ps4kit-build/src/mesa worktree add -b wineps4-gl ~/wineps4-build/src/mesa-gl ps4-kit
#   (then the commits of OrbisWeb's wisp-egl branch and its uncommitted changes, see NOTES.md v00.74)
# Output: ~/wineps4-build/build/mesa-gl. app/CMakeLists.txt links its RADV and GL libraries into wineps4.bin in
# place of the kit's Mesa build (two RADVs would collide); wineps4-lite.bin has no Mesa at all.
set -euo pipefail
source "$HOME/ps4-kit/toolchain/env.sh"
SRC="$HOME/wineps4-build/src/mesa-gl"
B="$HOME/wineps4-build/build/mesa-gl"
CROSS="$PSB/mesa-ps4-cross.ini"
export PATH="$PSB/host-tools/bin:$PSB/mesa-venv/bin:$PATH"
[ -d "$SRC" ] || { echo "no $SRC (see the top of this script)" >&2; exit 1; }

PATCH_DIR="$(cd "$(dirname "$0")" && pwd)/../patches"
PATCHES=("$PATCH_DIR/mesa-ps4-trace.patch" "$PATCH_DIR/mesa-ps4-upload.patch" "$PATCH_DIR/mesa-ps4-hang.patch" "$PATCH_DIR/mesa-ps4-reclaim.patch" "$PATCH_DIR/mesa-ps4-vgprs.patch" "$PATCH_DIR/mesa-ps4-klog.patch")
# (not in the build's identity below: they change no shader, and a new identity throws every console's shader cache away)
LATER=("$PATCH_DIR/mesa-ps4-recorder.patch" "$PATCH_DIR/mesa-ps4-pieces.patch" "$PATCH_DIR/mesa-ps4-pack.patch" "$PATCH_DIR/mesa-ps4-log.patch")
# how many of the series the tree has already (undone together, as one patch: they touch the same lines), then the rest
ALL=("${PATCHES[@]}" "${LATER[@]}")
for ((have = ${#ALL[@]}; have > 0; have--)); do
    cat "${ALL[@]:0:have}" | git -C "$SRC" apply --reverse --check 2>/dev/null && break
done
for patch in "${ALL[@]:have}"; do git -C "$SRC" apply "$patch"; done
BUILD_ID="$({ git -C "$SRC" rev-parse HEAD; cat "${PATCHES[@]}"; } | sha1sum | cut -c1-40)"
# The compiler gets a profile of the driver at work (patches/mesa-radv.profdata, made by scripts/profile-mesa.sh on the
# PC): which way its branches go and which functions are hot. It moves and inlines code, the driver does the same, so the
# shader cache keeps its identity (BUILD_ID leaves the profile out). A function changed since is compiled without one until the
# next profile. WINEPS4_MESA_PROFILE=0: without. The flags are fixed when the folder is set up, so other flags (or another
# profile) mean a new folder.
PROFILE="$PATCH_DIR/mesa-radv.profdata"
extra="'-fomit-frame-pointer'"   # (clang keeps frame pointers for a FreeBSD target; nothing reads them)
stamp=""
if [ "${WINEPS4_MESA_PROFILE:-1}" != 0 ] && [ -f "$PROFILE" ]; then
    extra="$extra, '-fprofile-use=$(realpath "$PROFILE")', '-mllvm', '-static-func-full-module-prefix=false', '-Wno-profile-instr-out-of-date', '-Wno-profile-instr-unprofiled'"
    stamp="$(sha1sum < "$PROFILE")"
fi
MYCROSS="$B.cross.ini"
mkdir -p "$(dirname "$B")"
sed -E "s#^(c|cpp)_args = \\[#&$extra, #" "$CROSS" > "$MYCROSS"
stamp="$stamp $(sha1sum < "$MYCROSS")"
[ "$(cat "$B/.wineps4-flags" 2>/dev/null)" = "$stamp" ] || rm -rf "$B"
[ "${1:-}" = setup ] && rm -rf "$B"
if [ ! -f "$B/build.ninja" ]; then
    meson setup "$B" "$SRC" -Dbuildtype=release -Db_ndebug=true -Ddefault_library=static -Dvulkan-drivers=amd \
        -Dgallium-drivers=zink -Dplatforms= -Dllvm=disabled -Damd-use-llvm=false -Dopengl=true -Dgles1=disabled \
        -Dgles2=enabled -Dglx=disabled -Degl=enabled -Dgbm=disabled -Dglvnd=disabled -Dzstd=disabled \
        -Dexpat=disabled -Dxmlconfig=disabled -Dvalgrind=disabled -Dlibunwind=disabled -Dlmsensors=disabled \
        -Dbuild-tests=false -Dshader-cache=enabled -Dvulkan-layers= -Dtools= -Dvideo-codecs= \
        -Dspirv-tools=disabled -Dperfetto=false -Dselinux=false -Dgallium-va=disabled -Dgallium-rusticl=false \
        -Dgallium-extra-hud=false -Dps4-gl=false -Dradv-build-id="$BUILD_ID" --cross-file="$MYCROSS" \
        > "$B.setup.log" 2>&1 || { tail -40 "$B.setup.log"; exit 1; }
else
    meson configure "$B" -Dradv-build-id="$BUILD_ID" > /dev/null
fi
echo "$stamp" > "$B/.wineps4-flags"

ninja -C "$B" -t targets all 2>/dev/null | cut -d: -f1 | grep '\.a$' | sort > "$B/.targets"
grep -v -e '/tests\?/' -e 'gtest' "$B/.targets" > "$B/.libs"
ninja -C "$B" -j"${JOBS:-12}" $(cat "$B/.libs") > "$B.build.log" 2>&1 || { grep -E "error|FAILED" "$B.build.log" | head -30; exit 1; }
echo "mesa-gl: $(git -C "$SRC" log --oneline ps4-kit..HEAD | wc -l) commits on the kit's Mesa, $(wc -l < "$B/.libs") libraries in $B"
