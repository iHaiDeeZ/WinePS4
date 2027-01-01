# Building WinePS4

WinePS4 builds on **[ps4-kit](https://github.com/iHaiDeeZ/ps4-kit)**, the shared PS4 base of these ports. v01.64
and later need ps4-kit `a591304` or newer (v01.31 was built with `d01df4b`, v00.71 with `56b3d86`). The steps below
are how the release package is made, so the Wine changes and the build stay open to read.
The build makes two images of the app: `wineps4.bin` and `wineps4-lite.bin` (without Mesa, for Windows' background
programs and launchers); `app/package.sh` puts both in the package.

Everything runs in WSL (Ubuntu), with this repository at `~/wineps4` and ps4-kit at `~/ps4-kit`.

1. **Wine 11.0 with the PS4 patch**, at `~/wine-ps4-build/src/wine`:

   ```bash
   git clone --branch wine-11.0 --depth 1 https://gitlab.winehq.org/wine/wine.git ~/wine-ps4-build/src/wine
   cd ~/wine-ps4-build/src/wine && git am ~/wineps4/patches/wine-ps4.patch
   ```

2. **The PC's Wine build**, which makes the Windows side: Wine's PE DLLs and programs (64-bit and 32-bit), the
   headers made from IDL files, and the tools. In `~/wine-ps4-build/build/wine-wow64`:

   ```bash
   ../../src/wine/configure --enable-archs=i386,x86_64 --prefix=$HOME/wine-ps4-build/install/wine-wow64 \
       --without-x --without-wayland --without-freetype --without-gstreamer --without-pulse --without-alsa \
       --without-oss --without-cups --without-dbus --without-sane --without-krb5 --without-gphoto \
       --without-opencl --without-pcap --without-usb --without-v4l2 --without-netapi --without-gnutls \
       --without-sdl --without-udev --without-capi --without-pcsclite --without-ffmpeg --without-opengl \
       --without-fontconfig
   make -j$(nproc) && make install
   ```

3. **The prefix** the package carries, made by that Wine:
   `WINEPREFIX=$HOME/wine-ps4-build/prefix-wow64 $HOME/wine-ps4-build/install/wine-wow64/bin/wine wineboot --init`.

4. **The PS4's libraries** in `~/wineps4-build`: FreeType 2.13.3, static, in `freetype/` (built with ps4-kit's
   toolchain); FFmpeg 7.1.1 for games' videos and the desktop's pictures in `ffmpeg-media/`
   (`scripts/build-ffmpeg-media.sh`, with `scripts/ffmpeg-media.patch`), and its image decoders alone for the lite
   image in `ffmpeg-img/` (`scripts/build-ffmpeg-img.sh`). Schannel (HTTPS) and bcrypt use the sysroot's OpenSSL.

   **Mesa with OpenGL** (v00.74 on): RADV and EGL + desktop OpenGL on Zink, static, in `build/mesa-gl`
   (`scripts/build-mesa-gl.sh`). Its source is a worktree of ps4-kit's Mesa on a branch of its own: the kit's
   `ps4-kit` branch, the Zink commits of OrbisWeb's `wisp-egl` branch, and one commit with OrbisWeb's static EGL
   changes (`git -C ~/ps4kit-build/src/mesa worktree add -b wineps4-gl ~/wineps4-build/src/mesa-gl ps4-kit`, then
   `git cherry-pick ps4-kit..wisp-egl` and that commit). `wineps4.bin` links it in place of the kit's Mesa build.
   WinePS4's own later commits on that branch (`ac_ps4_quiesce`, among others) aren't in this repository yet;
   `patches/mesa-ps4-*.patch`, which the script applies, go on top of them. So this step can't be repeated from this
   repository alone.

5. **DXVK 3.1.1**: its release from [github.com/doitsujin/dxvk](https://github.com/doitsujin/dxvk/releases),
   unpacked to `~/wineps4-build/dxvk-3.1.1`.

   **Wine Mono 10.4.1 and wine-gecko 2.47.4**: `scripts/fetch-addons.sh` downloads WineHQ's shared-install files to
   `~/wineps4-build/addons` and checks them; `scripts/make-media-reg.sh` makes `app/media/system.reg`, the media
   registrations the package's prefix gets.

   **gbe_fork** (optional, for Start without Steam): `scripts/build-gbe.ps1` on Windows with Visual Studio clones its
   release tag and builds `steam_api.dll` and `steam_api64.dll` into `deps/gbe-out` (never committed). Without it the
   package builds and Settings > Apps says it isn't there.

6. **The test programs**: `tests/build.sh` (mingw-w64, and the Wine build's `winegcc` for the 32-bit one).

7. **The app and its package**:

   ```bash
   cd ~/wineps4
   WINEPS4_VERSION=01.31 app/build.sh all
   WINEPS4_VERSION=01.31 app/package.sh
   ```

   `app/build.sh` compiles Wine's Unix side (ntdll, wineserver, win32u, `wineps4.drv` and the other modules' Unix
   halves) with `port/` and the desktop in `shell/` into one PS4 executable. `app/package.sh` puts it in
   `out/WinePS4-vXX.YY.pkg` with the Windows side, the prefix, DXVK, Wine Mono, wine-gecko, gbe_fork, the fonts and the
root certificates.

How the port works, and what changed in each version: [NOTES.md](../NOTES.md).
