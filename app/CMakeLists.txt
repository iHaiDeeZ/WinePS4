# WinePS4: Wine's Unix side (ntdll.so + wineserver) built into one PS4 eboot on ps4-kit.
#   app/build.sh
# The Windows side (ntdll.dll, kernel32.dll, ...) is ordinary PE code from the host build
# (scripts/build-host-wine.sh) and is packaged next to the eboot.
cmake_minimum_required(VERSION 3.20)
project(wineps4 C CXX ASM)
# clang keeps a frame pointer in every function for a FreeBSD target, also at -O3 (for Linux it does not). Nothing here
# reads them: crash logs scan the stack, C++ exceptions use .eh_frame. (Before the include: the kit's runtime too.)
add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:-fomit-frame-pointer>)
include($ENV{HOME}/ps4-kit/ps4-kit.cmake)

set(WINEPS4_VERSION "00.00" CACHE STRING "Version shown in the log")

# Where the app's image starts: off 0x400000, which 32-bit programs without relocations need. The
# kit's linker script starts there, and package.sh makes the eboot ET_SCE_EXEC (mapped where it was
# linked; the eboot.bin launcher, app/launcher, starts it). Below 2 GiB: the kit's weak hooks
# resolve to 0, which code higher up can't reach (R_X86_64_PC32).
set(WINEPS4_IMAGE_BASE 0x60000000)
file(READ ${PS4_LINK_SCRIPT} HIGH_SCRIPT)
string(FIND "${HIGH_SCRIPT}" ". = ${WINEPS4_IMAGE_BASE};" HIGH_POS)
if (HIGH_POS EQUAL -1)
    string(REPLACE "SECTIONS\n{" "SECTIONS\n{\n\t. = ${WINEPS4_IMAGE_BASE};" HIGH_SCRIPT "${HIGH_SCRIPT}")
    string(FIND "${HIGH_SCRIPT}" ". = ${WINEPS4_IMAGE_BASE};" HIGH_POS)
    if (HIGH_POS EQUAL -1)
        message(FATAL_ERROR "the linker script's SECTIONS { was not found")
    endif ()
    # Wine's system call dispatcher first, before anything only one of the two images has: every process of the app writes
    # its address into the page they share (0x7ffe1000), so it must be the same in wineps4.bin and wineps4-lite.bin. With
    # the hot functions before it (v01.58 to v01.60) the first game to start broke explorer, and a game started after that
    # never got its window. (The file's .text is its assembler functions; package.sh compares the two addresses.)
    # Functions the driver's profile calls hot (.text.hot.<name>, scripts/build-mesa-gl.sh) go side by side at the start of
    # the code; the plain rule leaves each between its file's cold ones. Without a profile there are none and nothing moves.
    string(REPLACE "*(.text .text.*)" "*signal_x86_64.c.obj(.text) *(.text.hot .text.hot.*) *(.text .text.*)" HIGH_SCRIPT "${HIGH_SCRIPT}")
    string(FIND "${HIGH_SCRIPT}" "*signal_x86_64.c.obj(.text)" HIGH_POS)
    if (HIGH_POS EQUAL -1)
        message(FATAL_ERROR "the linker script's .text rule was not found: the syscall dispatcher must come first")
    endif ()
    file(WRITE ${PS4_LINK_SCRIPT} "${HIGH_SCRIPT}")
endif ()
set(WINE_SRC $ENV{HOME}/wine-ps4-build/src/wine)
set(PORT ${CMAKE_CURRENT_LIST_DIR}/../port)

# Where the packaged files are on the console (see port/ps4_main.c).
set(WINE_APP_DIR /app0/wine)

set(WINE_UNIX_DEFS __WINESRC__ WINE_UNIX_LIB _NTSYSTEM_ _ACRTIMP= WINBASEAPI= __PS4_WINE__)
# FreeBSD code paths want FreeBSD headers OpenOrbis lacks: Wine sees a generic Unix, and the few
# FreeBSD pieces the PS4 does have are enabled by __PS4_WINE__ in the Wine patches.
set(WINE_UNIX_OPTS -U__FreeBSD__ -U__FreeBSD_kernel__ -fvisibility=hidden -fno-stack-protector -fno-strict-aliasing -fasynchronous-unwind-tables
    -include ${PORT}/include/ps4_wine_compat.h
    -Wno-unused-command-line-argument -Wno-incompatible-pointer-types -Wno-int-conversion
    -Wno-unknown-pragmas -Wno-pointer-sign -Wno-ignored-attributes -Wno-unused-function)

# --- ntdll's Unix half ---------------------------------------------------------------------------
set(NTDLL_UNIX cdrom debug env file loader loadorder process registry security serial server
    signal_x86_64 socket sync system tape thread virtual)
list(TRANSFORM NTDLL_UNIX PREPEND ${WINE_SRC}/dlls/ntdll/unix/)
list(TRANSFORM NTDLL_UNIX APPEND .c)
add_library(wine_ntdll_unix OBJECT ${NTDLL_UNIX} ${PORT}/wine_version.c)
target_include_directories(wine_ntdll_unix BEFORE PRIVATE ${PORT}/include ${WINE_SRC}/dlls/ntdll ${WINE_SRC}/include)
target_compile_definitions(wine_ntdll_unix PRIVATE ${WINE_UNIX_DEFS} LTC_NO_PROTOTYPES LTC_SOURCE
    BINDIR="${WINE_APP_DIR}/bin" LIBDIR="${WINE_APP_DIR}/lib" DATADIR="${WINE_APP_DIR}/share"
    SYSTEMDLLPATH="")
target_compile_options(wine_ntdll_unix PRIVATE ${WINE_UNIX_OPTS})

# --- wineserver ----------------------------------------------------------------------------------
# Runs as a thread of the same process (no fork on the PS4). Its objects are linked into one and
# every symbol but its entry point made local: wineserver and ntdll are separate programs on other
# systems and share names (fatal_error, debug_level, ...).
set(SERVER async atom change class clipboard completion console d3dkmt debugger device directory event fd
    file handle hook inproc_sync mailslot main mapping mutex named_pipe object process procfs ptrace queue
    region registry request semaphore serial signal sock symlink thread timer token trace unicode user
    window winstation)
list(TRANSFORM SERVER PREPEND ${WINE_SRC}/server/)
list(TRANSFORM SERVER APPEND .c)
add_library(wine_server OBJECT ${SERVER})
target_include_directories(wine_server BEFORE PRIVATE ${PORT}/include ${WINE_SRC}/server ${WINE_SRC}/include)
target_compile_definitions(wine_server PRIVATE ${WINE_UNIX_DEFS}
    BINDIR="${WINE_APP_DIR}/bin" DATADIR="${WINE_APP_DIR}/share")
target_compile_options(wine_server PRIVATE ${WINE_UNIX_OPTS})

set(SERVER_ONE ${CMAKE_CURRENT_BINARY_DIR}/wineserver-one.o)
add_custom_command(
    OUTPUT ${SERVER_ONE}
    COMMAND ld.lld-$ENV{CLANG_VER} -r -o ${SERVER_ONE}.tmp $<TARGET_OBJECTS:wine_server>
    COMMAND llvm-objcopy-$ENV{CLANG_VER} --keep-global-symbol=ps4_wineserver_main --keep-global-symbol=ps4_server_input --keep-global-symbol=ps4_ended_pids --keep-global-symbol=ps4_ended_count --keep-global-symbol=ps4_end_done
        --keep-global-symbol=ps4_park_stats --keep-global-symbol=ps4_request_seq
        --keep-global-symbol=ps4_server_where --keep-global-symbol=ps4_server_req --keep-global-symbol=ps4_server_req_pid
        --keep-global-symbol=ps4_request_name --keep-global-symbol=ps4_server_cursor
        --keep-global-symbol=ps4_server_zorder
        ${SERVER_ONE}.tmp ${SERVER_ONE}
    DEPENDS $<TARGET_OBJECTS:wine_server>
    COMMAND_EXPAND_LISTS
    VERBATIM)
add_custom_target(wine_server_one DEPENDS ${SERVER_ONE})

# --- win32u's and the display driver's Unix halves -----------------------------------------------
# Unix libraries (win32u.so, wineps4.so) on other systems: each is linked into one object whose
# hidden symbols are made local (they share names with ntdll's), and whose __wine_unix_call_funcs
# get names of their own, which the built-in table (port/ps4_unixlibs.c) gives ntdll's dlsym.
set(WINEPS4_FREETYPE $ENV{HOME}/wineps4-build/freetype)
# headers made from IDL files by the PC's Wine build (objidlbase.h, ...)
set(WINE_GEN_INCLUDE $ENV{HOME}/wine-ps4-build/build/wine-wow64/include)
file(GLOB WIN32U_UNIX ${WINE_SRC}/dlls/win32u/*.c ${WINE_SRC}/dlls/win32u/dibdrv/*.c)
list(REMOVE_ITEM WIN32U_UNIX ${WINE_SRC}/dlls/win32u/main.c)  # the PE side
add_library(wine_win32u_unix OBJECT ${WIN32U_UNIX})
target_include_directories(wine_win32u_unix BEFORE PRIVATE ${PORT}/include ${WINE_SRC}/dlls/win32u ${WINE_SRC}/include
    ${WINE_GEN_INCLUDE} ${WINEPS4_FREETYPE}/include)
target_compile_definitions(wine_win32u_unix PRIVATE ${WINE_UNIX_DEFS} _WIN32U_)
target_compile_options(wine_win32u_unix PRIVATE ${WINE_UNIX_OPTS})

file(GLOB PS4DRV_UNIX ${WINE_SRC}/dlls/wineps4.drv/*.c)
list(REMOVE_ITEM PS4DRV_UNIX ${WINE_SRC}/dlls/wineps4.drv/dllmain.c)  # the PE side
add_library(wine_ps4drv_unix OBJECT ${PS4DRV_UNIX})
target_include_directories(wine_ps4drv_unix BEFORE PRIVATE ${PORT}/include ${WINE_SRC}/dlls/wineps4.drv ${WINE_SRC}/include ${WINE_GEN_INCLUDE})
target_compile_definitions(wine_ps4drv_unix PRIVATE ${WINE_UNIX_DEFS})
target_compile_options(wine_ps4drv_unix PRIVATE ${WINE_UNIX_OPTS})

function(wine_unixlib_one name target)
    set(out ${CMAKE_CURRENT_BINARY_DIR}/${name}-one.o)
    set(prefix ${name})  # (a third argument: its tables named as another's: the lite image's driver)
    if (ARGC GREATER 2)
        set(prefix ${ARGV2})
    endif ()
    add_custom_command(
        OUTPUT ${out}
        COMMAND ld.lld-$ENV{CLANG_VER} -r -o ${out}.tmp $<TARGET_OBJECTS:${target}>
        COMMAND llvm-objcopy-$ENV{CLANG_VER} --localize-hidden
            --redefine-sym __wine_unix_call_funcs=${prefix}_unix_call_funcs
            --redefine-sym __wine_unix_call_wow64_funcs=${prefix}_unix_call_wow64_funcs ${out}.tmp ${out}
        DEPENDS $<TARGET_OBJECTS:${target}>
        COMMAND_EXPAND_LISTS
        VERBATIM)
    add_custom_target(${name}_one DEPENDS ${out})
    set(${name}_ONE ${out} PARENT_SCOPE)
endfunction()
wine_unixlib_one(win32u wine_win32u_unix)
wine_unixlib_one(wineps4drv wine_ps4drv_unix)
# (the driver without Vulkan, for wineps4-lite.bin below)
add_library(wine_ps4drv_unix_lite OBJECT ${PS4DRV_UNIX})
target_include_directories(wine_ps4drv_unix_lite BEFORE PRIVATE ${PORT}/include ${WINE_SRC}/dlls/wineps4.drv ${WINE_SRC}/include ${WINE_GEN_INCLUDE})
target_compile_definitions(wine_ps4drv_unix_lite PRIVATE ${WINE_UNIX_DEFS} WINEPS4_LITE)
target_compile_options(wine_ps4drv_unix_lite PRIVATE ${WINE_UNIX_OPTS})
wine_unixlib_one(wineps4drvlite wine_ps4drv_unix_lite wineps4drv)

# the other modules' Unix halves: name, the module's folder, its #pragma makedep unix files, then
# DEFS and the module's EXTRADEFS
function(wine_module_unixlib name dir)
    cmake_parse_arguments(M "" "" "SOURCES;DEFS;INCLUDES" ${ARGN})
    list(TRANSFORM M_SOURCES PREPEND ${WINE_SRC}/dlls/${dir}/)
    add_library(wine_${name}_unix OBJECT ${M_SOURCES})
    target_include_directories(wine_${name}_unix BEFORE PRIVATE ${PORT}/include ${WINE_SRC}/dlls/${dir} ${WINE_SRC}/include ${WINE_GEN_INCLUDE} ${M_INCLUDES})
    target_compile_definitions(wine_${name}_unix PRIVATE ${WINE_UNIX_DEFS} ${M_DEFS})
    target_compile_options(wine_${name}_unix PRIVATE ${WINE_UNIX_OPTS})
    wine_unixlib_one(${name} wine_${name}_unix)
    set(${name}_ONE ${${name}_ONE} PARENT_SCOPE)
endfunction()
wine_module_unixlib(ws2_32 ws2_32 SOURCES unixlib.c DEFS _WS2_32_)
# (nsiproxy: the network interfaces and the TCP/UDP tables for iphlpapi; getifaddrs and
# if_nameindex from the PS4's kernel, port/ps4_ifaddrs.c: the C library's ask Linux's netlink.
# Steam takes its web helper's connection only when the TCP table names its owner, v00.51)
wine_module_unixlib(nsiproxy nsiproxy.sys SOURCES icmp_echo.c ip.c ndis.c nsi.c tcp.c udp.c DEFS HAVE_NET_IF_H=1 _GNU_SOURCE)
# (dnsapi: the PS4's own Unix half, dlls/dnsapi/ps4.c (no libresolv): the DNS servers from the
# PS4's network settings, addresses through its resolver; GetAdaptersAddresses fails without them)
wine_module_unixlib(dnsapi dnsapi SOURCES ps4.c)
# (bcrypt: the PS4's own Unix half, dlls/bcrypt/ps4.c, on the sysroot's OpenSSL in place of GnuTLS:
# crypt32 checks ECDSA signatures through it; Steam's servers' certificates failed without it)
wine_module_unixlib(bcrypt bcrypt SOURCES ps4.c INCLUDES ${PS4_SYSROOT}/include)
wine_module_unixlib(mountmgr mountmgr.sys SOURCES cred.c dbus.c diskarb.c unixlib.c)
# (crypt32: the root certificates, from the package's list (Wine patch); no GnuTLS: no PFX import)
wine_module_unixlib(crypt32 crypt32 SOURCES unixlib.c DEFS _CRYPT32_)
# (secur32: Schannel's TLS, the PS4's own Unix half, dlls/secur32/schannel_ps4.c, on the sysroot's OpenSSL
# (libssl) in place of GnuTLS: WinHTTP's, WinINet's and programs' own HTTPS had no TLS before v01.21)
wine_module_unixlib(secur32 secur32 SOURCES schannel_ps4.c INCLUDES ${PS4_SYSROOT}/include)
# (opengl32: Steam's vgui2_s.dll imports it, and the DLL refuses to load without its Unix half
# (v00.48: "Could not load module 'bin/vgui2_s.dll'"); no GL driver behind it yet, so contexts fail)
wine_module_unixlib(opengl32 opengl32 SOURCES unix_thunks.c unix_wgl.c DEFS _OPENGL32_)
# (dwrite: DirectWrite's fonts through FreeType; Chromium (Steam's web view, Chrome) draws every
# letter with it)
wine_module_unixlib(dwrite dwrite SOURCES freetype.c INCLUDES ${WINEPS4_FREETYPE}/include)
# (winevulkan: programs' Vulkan, and DXVK's Direct3D, on the PS4's GPU: win32u's vulkan.c loads
# libvulkan.so.1 from the built-in table, RADV and ps4-kit's window system, linked in below)
wine_module_unixlib(winevulkan winevulkan SOURCES vulkan.c vulkan_thunks.c)
# (winebus: the PS4's controllers as Xbox 360 controllers for XInput, DirectInput and raw HID, from the
# desktop over a socket: dlls/winebus.sys/bus_ps4.c in SDL's place; udev and IOHID build as stubs)
wine_module_unixlib(winebus winebus.sys SOURCES bus_ps4.c bus_sdl.c bus_udev.c bus_iohid.c hid.c unixlib.c
    INCLUDES ${PORT}/include)
# FFmpeg, WinePS4's own builds (see NOTES.md): ffmpeg-media (scripts/build-ffmpeg-media.sh) for games'
# videos and the desktop's pictures in the whole image; ffmpeg-img (image decoders only, same FFmpeg
# 7.1.1 and headers) for the lite one, which plays no videos
set(WINEPS4_FFMPEG $ENV{HOME}/wineps4-build/ffmpeg-media)
set(WINEPS4_FFMPEG_IMG $ENV{HOME}/wineps4-build/ffmpeg-img)
# (winegstreamer: games' videos, Media Foundation's and DirectShow's parsers and decoders (MP4, ASF/WMV,
# AVI, MPEG; H.264, WMV, MPEG-1/2/4, VC-1, AAC, MP3, WMA) on FFmpeg in GStreamer's place:
# dlls/winegstreamer/unix_ffmpeg.c, the whole image only)
wine_module_unixlib(winegstreamer winegstreamer SOURCES unix_ffmpeg.c DEFS HAVE_FFMPEG=1
    INCLUDES ${WINEPS4_FFMPEG}/include)
set(MODULE_UNIXLIBS ws2_32 nsiproxy dnsapi bcrypt mountmgr crypt32 secur32 opengl32 dwrite winevulkan winegstreamer winebus)
set(MODULE_UNIXLIB_OBJECTS)
set(MODULE_UNIXLIB_TARGETS)
set(MODULE_UNIXLIB_OBJECTS_LITE)  # (all but winevulkan and winegstreamer)
foreach(m ${MODULE_UNIXLIBS})
    list(APPEND MODULE_UNIXLIB_OBJECTS ${${m}_ONE})
    list(APPEND MODULE_UNIXLIB_TARGETS ${m}_one)
    if (NOT m STREQUAL winevulkan AND NOT m STREQUAL winegstreamer)
        list(APPEND MODULE_UNIXLIB_OBJECTS_LITE ${${m}_ONE})
    endif ()
endforeach()

# --- The desktop ---------------------------------------------------------------------------------
# A Windows 11-style desktop on the CPU (shell/), with HENkaku's canvas (ps4_canvas.cpp).
set(SHELL_DIR ${CMAKE_CURRENT_LIST_DIR}/../shell)
add_library(wine_shell OBJECT ${SHELL_DIR}/desktop.cpp ${SHELL_DIR}/library.cpp ${SHELL_DIR}/libraryview.cpp ${SHELL_DIR}/coverart.cpp ${SHELL_DIR}/gameprofile.cpp ${SHELL_DIR}/d3dversions.cpp ${SHELL_DIR}/webget.cpp ${SHELL_DIR}/updates.cpp ${SHELL_DIR}/tricks.cpp ${SHELL_DIR}/nosteam.cpp ${SHELL_DIR}/screen.cpp ${SHELL_DIR}/input.cpp ${SHELL_DIR}/keyboard.cpp ${SHELL_DIR}/fileops.cpp ${SHELL_DIR}/picture.cpp ${SHELL_DIR}/winwindows.cpp
    ${SHELL_DIR}/exeicon.cpp ${SHELL_DIR}/hwkeyboard.cpp ${SHELL_DIR}/usbmouse.cpp ${SHELL_DIR}/gamepad.cpp ${SHELL_DIR}/ps4_canvas.cpp ${SHELL_DIR}/stb_impl.c)
# FFmpeg for the pictures stb can't read (WebP, HEIC, TIFF, ...), WINEPS4_FFMPEG above
target_include_directories(wine_shell BEFORE PRIVATE ${SHELL_DIR} ${SHELL_DIR}/compat ${SHELL_DIR}/third_party ${WINEPS4_FFMPEG}/include ${PS4_SYSROOT}/include)
target_compile_definitions(wine_shell PRIVATE WINEPS4_VERSION="${WINEPS4_VERSION}" FMT_HEADER_ONLY)
target_compile_options(wine_shell PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-std=c++20> -O2)

# --- The app -------------------------------------------------------------------------------------
add_executable(wineps4 ${PORT}/ps4_main.c ${PORT}/ps4_wine_port.c ${PORT}/ps4_wine_vm.c ${PORT}/ps4_wine_dirs.c ${PORT}/unused_reals.c ${PORT}/ps4_spawn_desk.c
    ${PORT}/ps4_unixlibs.c ${PORT}/ps4_net.c ${PORT}/ps4_ifaddrs.c ${PORT}/ps4_audio_desk.c ${PORT}/ps4_kstate.c ${PORT}/ps4_codeprof.c ${PORT}/ps4_framereport.c ${PORT}/ps4_ntsync.c ${PORT}/ps4_engine.c
    $<TARGET_OBJECTS:wine_ntdll_unix> ${SERVER_ONE} ${win32u_ONE} ${wineps4drv_ONE} ${MODULE_UNIXLIB_OBJECTS} $<TARGET_OBJECTS:wine_shell>)
add_dependencies(wineps4 wine_server_one win32u_one wineps4drv_one ${MODULE_UNIXLIB_TARGETS})
target_include_directories(wineps4 BEFORE PRIVATE ${PORT}/include ${WINE_SRC}/include ${WINEPS4_FREETYPE}/include)
# (v01.46: libcurl and libzstd for the desktop's downloads, shell/webget.cpp and d3dversions.cpp)
target_link_libraries(wineps4 PRIVATE ${WINEPS4_FREETYPE}/lib/libfreetype.a ${PS4_SYSROOT}/lib/libcurl.a ${PS4_SYSROOT}/lib/libzstd.a ${PS4_SYSROOT}/lib/libz.a ${PS4_SYSROOT}/lib/libssl.a ${PS4_SYSROOT}/lib/libcrypto.a)
target_compile_definitions(wineps4 PRIVATE WINEPS4_VERSION="${WINEPS4_VERSION}" WINE_APP_DIR="${WINE_APP_DIR}")
target_compile_options(wineps4 PRIVATE -U__FreeBSD__)
target_link_libraries(wineps4 PRIVATE SceVideoOut ScePad SceUserService SceMouse SceKeyboard SceIme SceImeDialog SceCommonDialog SceNetCtl SceAudioOut)
target_link_libraries(wineps4 PRIVATE ${WINEPS4_FFMPEG}/lib/libavformat.a ${WINEPS4_FFMPEG}/lib/libavcodec.a
    ${WINEPS4_FFMPEG}/lib/libswscale.a ${WINEPS4_FFMPEG}/lib/libswresample.a ${WINEPS4_FFMPEG}/lib/libavutil.a)
ps4_kit_app(wineps4)
# RADV (Mesa's Vulkan driver on GNM) and ps4-kit's window system, in its window mode for programs' windows
# (wineps4.drv's vulkan.c), and OpenGL (v00.74): Mesa's EGL (surfaceless) and desktop GL on Zink on that RADV, for
# wineps4.drv's opengl.c and win32u's EGL driver. Both from WinePS4's Mesa build (scripts/build-mesa-gl.sh: the kit's
# Mesa with OrbisWeb's Zink and static EGL), not the kit's: two RADVs would collide. As OrbisWeb links its GPU web
# process: whole archives (Mesa's dispatch refers to entry points through weak symbols), but libvulkan_util a plain
# one (libzink.a carries 15 of its objects).
set(WINEPS4_MESA_GL $ENV{HOME}/wineps4-build/build/mesa-gl CACHE PATH "WinePS4's Mesa build with OpenGL")
set(WINEPS4_MESA_GL_SRC $ENV{HOME}/wineps4-build/src/mesa-gl CACHE PATH "its source")
set(WINEPS4_RADV_LIBS src/amd/vulkan/libvulkan_radeon.a src/amd/common/libamd_common.a src/amd/compiler/libaco.a
    src/amd/addrlib/libaddrlib.a src/compiler/spirv/libvtn.a src/compiler/nir/libnir.a src/compiler/libcompiler.a
    src/util/libxmlconfig.a src/util/libmesa_util.a src/util/libmesa_util_simd.a src/util/libmesa_util_clflush.a
    src/util/libmesa_util_clflushopt.a src/util/libparson.a src/util/blake3/libblake3.a src/c11/impl/libmesa_util_c11.a)
set(WINEPS4_GL_LIBS src/egl/libEGL.a src/gallium/targets/dri/libgallium-26.0.8.a src/gallium/drivers/zink/libzink.a
    src/gallium/auxiliary/libgallium.a src/gallium/auxiliary/pipe-loader/libpipe_loader_static.a
    src/gallium/winsys/sw/null/libws_null.a src/gallium/winsys/sw/wrapper/libwsw.a src/gallium/winsys/sw/dri/libswdri.a
    src/gallium/auxiliary/libgalliumvl.a src/mesa/libmesa.a src/mesa/libmesa_sse41.a
    src/mesa/glapi/glapi/libglapi_bridge.a src/mesa/glapi/shared-glapi/libglapi.a src/compiler/glsl/libglsl.a
    src/compiler/glsl/glcpp/libglcpp.a src/loader/libloader.a)
list(TRANSFORM WINEPS4_RADV_LIBS PREPEND "${WINEPS4_MESA_GL}/")
list(TRANSFORM WINEPS4_GL_LIBS PREPEND "${WINEPS4_MESA_GL}/")
target_sources(wineps4 PRIVATE ${PS4_KIT_DIR}/gpu/ps4_vk_wsi.cpp ${PORT}/ps4_gl.c)
target_include_directories(wineps4 PRIVATE ${PS4_KIT_DIR}/gpu ${WINEPS4_MESA_GL_SRC}/include)
target_link_libraries(wineps4 PRIVATE --whole-archive ${WINEPS4_RADV_LIBS} ${WINEPS4_GL_LIBS} --no-whole-archive
    ${WINEPS4_MESA_GL}/src/vulkan/util/libvulkan_util.a ${WINEPS4_MESA_GL}/src/vulkan/runtime/libvulkan_lite_runtime.a
    ${PS4_SYSROOT}/lib/libz.a -lSceVideoOut -lSceSystemService)

# --- The app without the GPU's driver ------------------------------------------------------------
# wineps4-lite.bin: the same app without RADV (Mesa) and Vulkan, for the processes that draw no 3D:
# Windows' background programs, explorer, wineboot, launchers and their web helpers
# (port/ps4_spawn_desk.c, program_image_file). Every process maps its image whole into the memory the
# app's processes share: Mesa is about half of the whole one's 50 MB (v00.72).
add_executable(wineps4lite ${PORT}/ps4_main.c ${PORT}/ps4_wine_port.c ${PORT}/ps4_wine_vm.c ${PORT}/ps4_wine_dirs.c ${PORT}/unused_reals.c ${PORT}/ps4_spawn_desk.c
    ${PORT}/ps4_unixlibs.c ${PORT}/ps4_net.c ${PORT}/ps4_ifaddrs.c ${PORT}/ps4_audio_desk.c ${PORT}/ps4_kstate.c ${PORT}/ps4_codeprof.c ${PORT}/ps4_framereport.c ${PORT}/ps4_ntsync.c ${PORT}/ps4_engine.c
    $<TARGET_OBJECTS:wine_ntdll_unix> ${SERVER_ONE} ${win32u_ONE} ${wineps4drvlite_ONE} ${MODULE_UNIXLIB_OBJECTS_LITE} $<TARGET_OBJECTS:wine_shell>)
add_dependencies(wineps4lite wine_server_one win32u_one wineps4drvlite_one ${MODULE_UNIXLIB_TARGETS})
target_include_directories(wineps4lite BEFORE PRIVATE ${PORT}/include ${WINE_SRC}/include ${WINEPS4_FREETYPE}/include)
# (v01.46: libcurl and libzstd for the desktop's downloads, shell/webget.cpp and d3dversions.cpp)
target_link_libraries(wineps4lite PRIVATE ${WINEPS4_FREETYPE}/lib/libfreetype.a ${PS4_SYSROOT}/lib/libcurl.a ${PS4_SYSROOT}/lib/libzstd.a ${PS4_SYSROOT}/lib/libz.a ${PS4_SYSROOT}/lib/libssl.a ${PS4_SYSROOT}/lib/libcrypto.a)
target_compile_definitions(wineps4lite PRIVATE WINEPS4_VERSION="${WINEPS4_VERSION}" WINE_APP_DIR="${WINE_APP_DIR}" WINEPS4_LITE)
target_compile_options(wineps4lite PRIVATE -U__FreeBSD__)
target_link_libraries(wineps4lite PRIVATE SceVideoOut ScePad SceUserService SceMouse SceKeyboard SceIme SceImeDialog SceCommonDialog SceNetCtl SceAudioOut SceSystemService)
target_link_libraries(wineps4lite PRIVATE ${WINEPS4_FFMPEG_IMG}/lib/libavformat.a ${WINEPS4_FFMPEG_IMG}/lib/libavcodec.a
    ${WINEPS4_FFMPEG_IMG}/lib/libswscale.a ${WINEPS4_FFMPEG_IMG}/lib/libavutil.a)
ps4_kit_app(wineps4lite)
