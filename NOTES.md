# WinePS4 notes

## Probe v00.01 results (.90, FW 13.52, 2026-10-31) - logs/probe-v00.01.log

Works:
- Fixed mappings at 0x10000, 0x10000000, 0x7ffe0000 (KUSER_SHARED_DATA), 0x140000000, 0x180000000:
  plain `mmap(MAP_FIXED)` + `mprotect(RWX)` runs code (no special exec API needed).
- 4089 MiB below 4 GiB reserved in one call (0x6e0000-0x100000000): WoW64 address space is there.
- Faults: SIGSEGV with si_addr, trapno 12, err (write bit); SIGILL/SIGTRAP/SIGFPE. Changing rip/rax in
  the context and returning works (Wine's exception dispatch model).
- GS base: sysarch(AMD64_SET_GSBASE) per thread, kept across sleeps and threads; gs:[0x30] TEB works.
- 32-bit mode: selector 0x33 is a DPL-3 32-bit code segment; `lretq` to it ran 32-bit code and a far
  jump back to 0x43 returned. Preemption in 32-bit mode is fine. => Wine's new WoW64, no translator.
- pthread_kill(SIGUSR1) stops a thread in 31 us with its context (SuspendThread).
- 48 threads at once; socketpair + SCM_RIGHTS descriptor passing (wineserver protocol).

Problems:
- **The eboot sits at 0x400000-0x6e0000**: 32-bit exes without relocations (most pre-2010 games) need
  0x400000. The Wine eboot will be bigger. Need: load the eboot elsewhere (ET_SCE_EXEC at another
  link base?), or a tiny eboot + Wine in a module loaded high.
- **16 KiB protection granularity**: mprotect of one 4 KiB page changes the whole 16 KiB page.
  Wine must use the union of the section protections per 16 KiB page (host page size handling).
- **No exec from file mappings** (PROT_EXEC file map succeeds but faults with err 0x15): copy PE images
  into anonymous memory (Wine already can).
- **GS inside a signal handler is not the TEB** (reads 0 at gs:[0x30]; the mcontext has the thread's, at +0x448: slot
  137, not the slot 93 that was read here, v01.53); it is
  back after the handler returns. Wine's handlers must get the TEB another way (pthread TLS) and
  re-set GS if they need it.
- No LDT (i386_get_ldt EINVAL): no 16-bit programs.
- CPU: SSE4.2 + AVX1, no AVX2/FMA/BMI2/FSGSBASE. Memory: 4608 MiB direct, ~442 MiB flexible free.
- VirtualQuery does not list system modules (libkernel etc.), so "free" ranges are only free of the
  app's own mappings; mapping MAP_FIXED there still worked for every address tried.

## More than 7 processes (study, v00.49, 2026-11-04)

The limit: every Windows process is a PS4 local process (`sceSystemServiceAddLocalProcess`), and the
PS4 refuses the 8th one an app asks for (0x80aa0008); 7 ran at once in v00.43's test. Windows' own take
4 of them for good: services.exe, winedevice.exe (mountmgr.sys), explorer.exe (the desktop window) and
rpcss.exe (COM). That leaves 3 for programs, and Chromium programs start one process per page, one for
the GPU, one for the network, a crash handler...: Steam (steam.exe + steamwebhelper.exe and its
children), Chrome and its installer (GoogleUpdater's processes) all ran out.

What was looked at:
- **fork / rfork / vfork + execve work** (process probe, 2026-11-01), but those processes are not the
  app's: closing the app from the PS4 menu kills only the app's own process, and the forked ones keep
  its VM and direct memory: "gbase_free_vm_space_2 has mapped memory", a page fault in the kernel and
  the sandbox's unmount stuck (a kernel panic, v00.30-00.42). Not safe as it is.
- **pdfork** (FreeBSD 9's process descriptors, syscall 518): its child gets SIGKILL when the descriptor
  closes, that is when the app dies, so forked processes would end with it. Untested: the PS4 may not
  have the call, and if the kill comes later than the PS4's teardown of the app it is still a panic.
  Only as an opt-in experiment on a console that may crash.
- **sceSystemServiceAddLocalProcessForJvm / ForPsmKit**: other kinds of local processes, maybe with
  their own count; signatures unknown (the PS4's own browser and PSM use them).
- **Fewer of Windows' own**: rpcss.exe could start when COM needs it and end when idle (1 more slot);
  explorer.exe owns the desktop window and the shell, it stays; mountmgr is the only winedevice driver.

Done in v00.49: **Chromium in one process**. A Chromium browser's first process (chrome.exe,
msedge.exe, steamwebhelper.exe, or an exe next to libcef.dll / v8_context_snapshot.bin /
chrome_100_percent.pak: CEF and Electron programs) gets `--single-process --no-sandbox --in-process-gpu
--disable-gpu --disable-breakpad` (ntdll's NtCreateUserProcess for one a program starts, the desktop's
launch for one started from Files). Steam is then 2 processes. Settings > Apps > "Chromium programs in
one process" turns it off (WINEPS4_CHROMIUM_ONE_PROCESS=0).

Next, by cost: rpcss started on demand and ended when idle; then a pdfork probe pkg, if a console that
may panic is acceptable for the test.

## The app's budget, and the 7 again (v00.50, 2026-11-04)

v00.49's log showed two walls: dllhost.exe and steamservice.exe refused at 7 processes (Chrome's
leftover GoogleUpdater service started 3-4 processes at every boot), and Steam's web helper dying on
its own DLLs with "Too many open files" while it had 60 descriptors (a new process: 12), although
every process may have 12556. The PS5_MihawkOS project (Wine on the PS5, same Sony services:
github.com/mihawk-99/PS5_MihawkOS, docs/WINDOWS_PROCESSES.md and its history) measured both:

- **One budget of about 250 open files for an app and all its local processes**, folders included. A
  file counts once however many processes hold it; dups, copies passed over a socket, sockets, pipes,
  kqueues, anonymous shared memory and mapped files whose descriptor is closed cost nothing. It is the
  kernel's budget: Orbis budgets per app Dmem, Vmem, Fmem, CpuSet, **File**, Socket, Equeue, Pipe,
  Device, Thread, IpSocket, each with a total and its use (RPCSX's Budget.hpp; budget_getid 609,
  budget_get 570, budget_set 571).
- **7 local processes for an app**, a count (128 MB children stop at the same number), nested or not
  (a local process asking gets the same "with 7 alive"). Past it on the PS5: processes started by the
  jailbreak's payload loader (elfldr: rfork from its own process, the child leaves its budget with
  budget_set(0)), outside every app: 32 ran at once, each with its own file budget (636), ending
  themselves when their stream closed.

v00.50 does what the measurements say: wineserver **parks** idle files (server/fd.c: beyond 128
parkable ones the least recently used are closed and opened again by name at the same file pointer;
not while locked, polled, lent to a program until that thread's next request, or when a dup's partner
is open) and programs no longer cache file descriptors of files and folders; each process's folder log
is opened per use (2 files for good in each before). Chrome's updater starts on demand; Steam's
start-up probes, install scripts and overlay are refused (Settings > Apps); wine.log has the kernel's
budget table at start and in every census, and a probe: whether a vfork child of the app may
budget_set(0) (it then ends at once).

Past 7 on the PS4, if the probe says a child may leave the budget: a process forked from the app that
leaves it, runs from a copy of wineps4.bin outside /app0 (the sandbox's unmount waited for ours, v00.4x),
uses no direct memory and ends itself when its control socket closes; the panic at the app's close
(v00.30-00.42) is the test it has to pass, on a console that may crash.

## Past the 7, and Chromium's 32 GiB (v00.51, 2026-11-04)

v00.50's log: the probe's child left the app's budget (budget_set 0 gave 0, its budget then 0);
steamservice.exe was refused at 7 twice; Steam's web helper died at every start in chrome_elf.dll:
`mmap 0+0x800000000 prot 0 failed: Out of memory`. Chromium reserves 32 GiB less 64 KiB for its
memory pools, and without an address the PS4 looks only in its own part of the address space below
32 GiB (0x400000-0x7ffffc000, shadPS4's SYSTEM_MANAGED area; the app's own starts at 64 GiB,
0x1000000000, and ends at 0xfc00000000, where the VM layer's probe found its limit): it never fits.

v00.51:
- port/ps4_wine_vm.c: a reservation the kernel refuses without an address goes down from the top of
  the app's part, a GiB at a time, in pieces of 4 GiB at most, each where it was asked for (fixed
  reservations in pieces too, unmapped in pieces); wine.log says so each time. A GiB reserved whole
  has no page table until a page of it is backed (a table is 256 KiB a GiB: 8 MiB for Chromium's).
- Processes outside the PS4's 7 (port/ps4_spawn_desk.c, port/ps4_wine_port.c ps4_spawn_outside):
  the desktop vforks, the child keeps only its socket to the desktop (descriptor 3; every other one
  closed one by one, no closefrom: an unknown system call is a SIGSYS), leaves the app's budget,
  execs /app0/wineps4.bin --wineps4-outside, and takes the same hand-off as a local process (HELLO,
  arguments/environment/descriptors, READY, STAT every second, EXIT). Windows' background programs
  and helpers start there first (services, winedevice, rpcss, plugplay, svchost, dllhost, msiexec,
  conhost, the command-line tools; Steam's steamservice and error reporters; Google's updater and
  crash handlers; games' crash reporters), any program once the 7 run. The 7 then hold explorer.exe
  and the programs: Steam, its web helper and a game have room. A first one that does not start is
  tried again in the app's budget, then none start outside (wine.log says each).
- What made the forked processes of v00.30-00.42 bring the PS4 down was the app's direct memory in
  processes the system doesn't count as the app's (klog: "gbase_free_vm_space_2 has mapped memory
  vmid:1" while the app was suspended, then "Fatal trap 12"; they all ran in vm#1/dmem#1). So these
  map none: the program heap (ps4-kit's new regular_only option: no direct memory, no system pool,
  no overflow heaps; 96 MiB at most) and every Wine page (256 MiB at most, WINEPS4_OUTSIDE_MAX_MB)
  come from regular flexible memory, which nothing limits there but the console (a forked child once
  asked for 4 GiB of it and the PS4 froze). They tell they are outside by their parent: the desktop
  writes its pid to /data/WinePS4/.desktop-pid; local processes are the system's children.
- They end with the desktop: their socket's end (the desktop gone, however) makes them exit at once;
  Power > Exit kills them with the rest. Closing from the PS4 menu is the test they have to pass.
- Settings > Apps > "More than 7 processes (test)" (WINEPS4_OUTSIDE=0 turns it off); Task Manager
  marks them "(outside the 7)" and its Performance page counts both.

## Steam's window, and the outside processes' memory (v00.52, 2026-11-04)

v00.51's log (logs/v00.51, with Steam's own logs): the processes outside the 7 started (services,
winedevice and rpcss outside, budget 0, "regular flexible memory runs code"), and Chromium's 32 GiB
reservations went high (four at 0xf3c0000000 and below). Steam's web helper then ran: it made its
window, loaded Steam's UI (steamloopback.host/index.html) and tried to reach steam.exe over a
websocket on 127.0.0.1, which steam.exe rejected every time (transport_steamui.txt: "Websocket
connection from: https://steamloopback.host ... TCP connection request ... Connection rejected"),
until it gave up and restarted itself. steam.exe takes the connection only from its own web helper,
whose process it finds in the TCP table (GetExtendedTcpTable's owning pid; Wine's wineserver keeps
that table, get_tcp_connections), and the table comes through nsiproxy.sys, whose Unix half was not
built: every program also had "GetAdaptersAddresses failed: 2".

The processes outside the 7 share one pool of regular flexible memory, ~420 MiB at the start, the
local processes have their own (803 MiB each): services.exe took ~160 MiB of it (a 96 MiB heap,
mapped whole), winedevice ~130, and rpcss.exe (COM), steamservice.exe and Steam's error reporter
found 29, 5 and 7 MiB: none started.

v00.52:
- nsiproxy.so built in (app/CMakeLists.txt), with port/ps4_ifaddrs.c: getifaddrs, if_nameindex,
  if_nametoindex, if_indextoname from FreeBSD's SIOCGIFCONF (the C library's are musl's and ask a
  netlink socket the PS4 doesn't have), FreeBSD's ioctl numbers through the raw system call (the
  headers have Linux's), and ndis.c's hardware address from the link level entries (Wine patch).
  The service starts with Windows again (it was on demand since v00.44), in MountMgr's
  winedevice.exe (same group): no process more.
- The outside processes' heap: 16 MiB, then overflow heaps of 16 MiB of regular flexible memory as
  it fills (ps4-kit: regular_only now has them; a bigger request gets one its size), 7 at most.
- Each outside process sends the pool's free memory with its figures; below 80 MiB no other starts
  outside: it goes among the 7.

## The crash: the PS4's own memory (v00.53, 2026-11-04)

v00.52 closed itself 72 s in, with no crash.log and wine.log cut short. GoldHEN's kernel log
(logs/v00.52/klog.txt) says why: a new local process (pid 395, Steam's) died as the PS4's C library
started in it, "# reason: Failed to create the system memory" (0xa002008f, ENOMEM), and the PS4
closes the whole app when one of its processes crashes (AppCrash, a core dump, every local process
killed, then the desktop). SceShellCore's memory table just before it listed the processes outside
the 7 as the system's (no title id), 107-119 MiB each: four of them had taken the pool the PS4
itself lives on down to 13 MiB (their own figure). Good news in the same log: they held none of the
app's direct memory, they all ended with the desktop, and the close was clean (no gbase panic).
nsiproxy loaded (eth0, lo0, wlan0, wlan1), GetAdaptersAddresses then failed with 1 instead of 2: the
IPv4 route table's "not implemented"; and it fails as a whole too when DnsQueryConfig has no servers
(dnsapi had no Unix half).

v00.53:
- The desktop's C heap in direct memory (384 MiB at most), out of the system's pool.
- Outside processes: no more of their memory once the pool would go below 128 MiB (port/
  ps4_wine_vm.c), a new one only with 256 MiB of it free, 3 overflow heaps at most; fresh flexible
  memory is no longer zero-filled by hand (the kernel's is zero; writing it made every page backed
  the console's at once); each one's memory in wine.log as it ends.
- nsiproxy's IPv4 route table (FreeBSD's routing sysctl through the raw system call, else the
  interfaces' networks and the PS4's gateway) and dnsapi's Unix half (dlls/dnsapi/ps4.c: DNS
  servers from sceNetCtl, A queries through getaddrinfo as DNS messages), so GetAdaptersAddresses
  succeeds. NetCtl is loaded first (ps4-kit: a call into an unloaded module ends the app); not in
  processes outside the 7.

## Steam's login: ECDSA certificates (v00.54, 2026-11-05)

v00.53 ran without a crash and Steam showed its login page (logs/v00.53): the UI's websocket to
steam.exe opened (nsiproxy's TCP table), GetAdaptersAddresses no longer failed (routes, DNS servers
192.168.0.1 from sceNetCtl), the outside pool started at 656 MiB with the desktop's heap in direct
memory. The login failed: Steam's connectivity test and its server list (HTTPS) worked, but every
connection to its login servers (WebSocket CMs, cmp*.steamserver.net) failed within a second, and
the console log said why: "Crypto API failed certificate check, error flags 0x00000008"
(CERT_TRUST_IS_NOT_SIGNATURE_VALID). Their chain is Let's Encrypt's ECDSA one (leaf P-256, YE1 and
Root YE P-384, ecdsa-with-SHA384, up to ISRG Root X2 and X1, both in the package's roots). Wine's
crypt32 checks RSA signatures itself (rsaenh) but ECDSA ones through bcrypt's Unix half, which is
GnuTLS's and not built: "key_asymmetric_create no encryption support".

v00.54: bcrypt's Unix half for the PS4 on the sysroot's OpenSSL 3.5 libcrypto (dlls/bcrypt/ps4.c,
Wine patch): RSA and ECC public keys imported, ECDSA and RSA (PKCS #1, PSS) signatures verified, keys
duplicated and destroyed, AES CBC/ECB/CFB8/GCM (GCM's tag on decryption from the plaintext encrypted
again). Key generation, private keys, signing, RSA encryption, export and key agreement return
STATUS_NOT_IMPLEMENTED. The eboot grows from 13 to 18.7 MB.

## Socket option numbers, and the USB keyboard (v00.55, 2026-11-05)

v00.54 (logs/v00.54): the certificate errors were gone and Steam's login server connection
completed (ConnectionCompleted, 162.254.192.99:27018, WebSocket), 30 s after the UI asked; the log
ended 10 s later without a result. Every quick ping of a login server still failed in the second
Steam asserted "Unable to set default socket options, error 10022" (WSAEINVAL). OpenOrbis'
netinet/in.h and netinet/tcp.h have Linux's IP, IPv6 and TCP option numbers (its SOL_SOCKET and
MSG_ ones are FreeBSD's or corrected already): IP_TOS 1 is FreeBSD's IP_OPTIONS, IP_TTL 2 its
IP_HDRINCL, IPV6_V6ONLY 26 its IPV6_CHECKSUM, TCP_KEEPIDLE 4 its TCP_NOPUSH.

v00.55:
- port/include/ps4_wine_compat.h: FreeBSD 9's IP_, IPV6_ and TCP_ numbers for all of Wine's Unix
  code; the options it lacks undefined so Wine takes its BSD ways (IP_RECVDSTADDR for IP_PKTINFO,
  IP_DONTFRAG/IPV6_DONTFRAG for MTU discovery); source-specific multicast undefined (musl's
  ip_mreq_source has another field order). TCP_INFO is FreeBSD's 32: wineserver's TCP table reads
  each socket's state with it (it failed before, so every connection was "established"), so
  port/include/netinet/tcp_fsm.h has FreeBSD's TCPS_ numbers (the server's own are Linux's).
- The USB keyboard ("Keyboard" mode) typed nothing in the desktop's Notepad or in Steam. It opens
  and reads (keyboard opened, connected, "the system has the keyboard" for a second), the layout
  agrees with OpenOrbis' OrbisKeyboardData, the routing and win32u's kbdus fallback look right: not
  found by reading. Settings > Diagnostics > Keyboard log (WINEPS4_KEY_LOG, on by default for now)
  logs the shape of each new read (count, slots, high bits, keys the table doesn't know) and where
  the presses went each second, never which keys.

## Steam's text, the PS4's keyboard for text fields, and Crash Bandicoot (v00.56, 2026-11-05)

v00.55 (logs/v00.55): the socket option numbers worked. Steam's quick pings of the login servers
succeed (174 ms), it connects to one and the sign-in page's QR code comes through it; polling that
sign-in fails ("Failed to poll auth session. Result 2. Transport Error: 2") only when the server ends
the connection, about 70 s after it was made ('Try another CM': nobody signed in on it). The user's
screenshot showed the sign-in window with its boxes, check box, button and QR code but no text at
all. Blink's last-resort font (Arial, Sans, MS UI Gothic, Microsoft Sans Serif, Segoe UI, Calibri,
Times New Roman, Courier New) was found nowhere (cef_log: remote_font_face_source.cc(392)
NOTREACHED, its loading fallback): DirectWrite's system fonts are the registry's Fonts key, and the
prefix had only Wine's Tahoma, Marlett, Symbol, Webdings and Wingdings (no C:\windows\Fonts at all).

The USB keyboard: libSceKeyboard's reads said a keyboard was connected but never had a key in the
whole session. The library has sceKeyboardSetProcessFocus: the system gives the keys to the process
it focuses. Apps get keyboards from libSceIme's keyboard (sceImeKeyboardOpen, events in sceImeUpdate).

Crash Bandicoot N. Sane Trilogy: it started (process 472), connected to the display,
then wrote nothing for 147 s, and ended (code 0) as Steam was started. It never asked for a D3D11
device in that time, and none could be made: Wine has no Vulkan here and wined3d's OpenGL finds no
pixel format (steam.exe's own D3D check: "Wine was built without Vulkan support", "Failed to find a
suitable pixel format"). 3D games need a GPU path (RADV, winevulkan, DXVK): not in v00.56.

v00.56:
- app/windows-fonts: Liberation 2.1.5 (Sans, Serif, Mono; SIL OFL 1.1, Ubuntu's fonts-liberation)
  beside Wine's own fonts in the package (/app0/wine/share/wine/fonts), so win32u lists them in the
  registry, where DirectWrite looks. port/ps4_main.c map_font_names adds the names programs ask for
  to HKCU\Software\Wine\Fonts\Replacements in user.reg before wineserver loads it (only the ones the
  key lacks): Arial, Helvetica, Segoe UI, Microsoft Sans Serif, Verdana, Calibri: Liberation Sans;
  Times New Roman, Georgia: Liberation Serif; Courier New, Consolas, Lucida Console: Liberation Mono.
- The USB keyboard through libSceIme's keyboard (system module 0x95; every user's keyboard, else the
  first user's): its presses and releases of USB HID usages make the held keys libSceKeyboard's reads
  gave (a key pressed and let go between two frames is held for one), so Windows' keys, its repeat
  and the lock lights are made as before; libSceKeyboard only if it doesn't open. What was typed while
  the system's keyboard dialog was up is dropped (it went there). The keyboard log adds a line a
  second of libSceIme's counts (presses, releases, repeats; never which keys).
- The PS4's keyboard opens by itself for a text field clicked (Settings > Bluetooth & devices, on by
  default; not while a USB keyboard types straight into programs). In a program: within 3 s of a
  click, its display driver tells of a caret shown or moved near the click (win32u's
  SetIMECompositionRect: Windows' text boxes), or of Chromium's text services focusing a text field
  (msctf's ThreadMgr_SetFocus, Wine patch: the focused document's context has a text store that
  isn't read-only; with its keyboard disabled it is a password field, and the PS4's keyboard hides
  what's typed): NotifyIMEStatus with PS4_TEXT_STATUS, PS4_DISPLAY_TEXT to the desktop. In the
  desktop's Notepad: half a second after a click in the text that chose nothing (a double click
  still chooses a word).
- A field already focused when clicked (Steam's sign-in focuses its first box itself) gives no news:
  one still focused 1.2 s after a click on its process's window, with no news meanwhile, opens the
  keyboard too. If the system refuses its keyboard dialog while libSceIme's keyboard is open, that
  keyboard is closed, the dialog tried again, and the keyboard opened again when the dialog closes.
- Programs saw no free memory at all (GlobalMemoryStatusEx: neither ntdll's Linux nor its BSD
  branch is built here), so Chromium was in critical memory pressure all the time ("Discarding
  multiple pages" every 5 s in cef_log). ntdll's get_performance_info has a PS4 branch (Wine patch):
  the app's direct memory is the RAM, its largest free run and the flexible memory free what's
  available (ps4_vm_memory_status).

## The web helper's crashes, the password keyboard (v00.57, 2026-11-05)

v00.56 (logs/v00.56): the fonts worked (text in Steam), the PS4's keyboard opened for the user name
by itself, and libSceIme's keyboard worked (2 keyboards, real presses; in PS4 + Keyboard mode they
are not sent to programs, by design). The password field's keyboard never opened: sceImeDialogInit
refused with 0x80bc0030 (INVALID_PARAM) each time: the password option takes the Basic Latin type
only (shadPS4's ime_dialog.cpp: option 4 needs type 1 or above Mail). Steam's web helper died four
times: once an access violation (a read at FFFFFFFFFFE01000, PartitionAlloc freeing near null; winedbg
came up), three times 0xE0000008 (Chromium's out-of-memory exit), each when the app's files were used
up ("files 257 of 257"): wineserver held 263 files, about 100 of them the temporary files of
sections (Chromium's shared memory) and about 70 Chromium's GPU shader caches on disk (GPUCache,
GrShaderCache, ShaderCache, GraphiteDawnCache, DawnWebGPUCache, DawnGraphiteCache: five files each,
some open three times) with the GPU off. A steam.exe started meanwhile crashed in virtual_init
(crash.log: an anonymous mmap failed, MAP_FAILED used: fault at 0xfffff), memory being short.
"Unable to set default socket options, error 10022" stayed: FreeBSD takes no IPPROTO_IP option on
an IPv6 socket (ip6_ctloutput: EINVAL), Windows does on a dual-stack one.

v00.57:
- The PS4's keyboard for a password: type Basic Latin with the password option.
- Chromium programs get --disable-gpu-shader-disk-cache (ntdll's and the desktop's switches).
- wineserver's sections in anonymous shared memory (port ps4_anon_shm: shm_open( SHM_ANON ) by its
  system call, 482) instead of temporary files, when the kernel allows it (else as before, logged).
- ntdll's do_setsockopt: an IPPROTO_IP option refused (EINVAL) on an IPv6 socket is IP_TOS as
  IPV6_TCLASS, IP_TTL as IPV6_UNICAST_HOPS, the rest taken as done; options the kernel still
  refuses are logged, each once (Settings > Diagnostics > Socket option log, WINEPS4_SOCKET_LOG).
- GlobalMemoryStatusEx's available memory leaves out the 256 MiB kept for the app.

## 3D games: Vulkan on the PS4's GPU, Direct3D through DXVK (v00.58, 2026-11-05)

Wine had no Vulkan here ("Wine was built without Vulkan support") and wined3d's OpenGL no pixel
format, so no Direct3D device could be made (Crash Bandicoot, Steam's own D3D check). ps4-kit has
the pieces the TTT2 and SSBU ports drew with: RADV (Mesa's Vulkan driver on GNM, ps4_kit_link_mesa)
and gpu/ps4_vk_wsi.cpp (a headless surface and swapchains flipped on VideoOut). A program's process
has no VideoOut (the desktop's), so the WSI got a window mode (ps4-kit 195da48: set_window_present):
swapchains of the size asked for, linear images in host-visible memory the CPU reads (cached where
there is such a type), and each present waits for the GPU and hands the frame to a hook.

v00.58:
- RADV and the kit's WSI linked into the app; port/include/config.h has SONAME_LIBVULKAN, and
  port/ps4_unixlibs.c gives win32u's vulkan.c a built-in libvulkan.so.1 (vkGetInstanceProcAddr and
  vkGetDeviceProcAddr through the kit's, which keeps its swapchain and drops binary semaphores from
  submits); winevulkan's Unix half is a module of the app (app/CMakeLists.txt).
- wineps4.drv's vulkan.c (Wine 11's driver interface: pVulkanInit): a window's surface is the kit's
  headless one (VK_KHR_win32_surface mapped to VK_EXT_headless_surface), and the hook sends each
  frame to the desktop as PIXELS of the top-level window at the client area's place (one write when
  the rows are packed; PS4_PIXELS_RGBA when the swapchain is R8G8B8A8). Vulkan log (Settings >
  Diagnostics, WINEPS4_VULKAN_LOG): the WSI's lines, frames a second among them, in wine.log.
- win32u's D3DKMT makes no Vulkan instance (Wine patch): its adapters' and display devices' GPU
  lookup would open the GPU in every process that asks (explorer, Steam).
- DXVK 3.1.1 (the official release, the version TTT2 ran on this RADV) in the package (/app0/wine/
  dxvk), copied into the prefix's system32 and syswow64 at start (install_dxvk); user.reg defaults
  (add_user_defaults, the font names' code made general): d3d8, d3d9, d3d10core, d3d11, dxgi native
  first; steam.exe and steamwebhelper.exe keep Wine's. Settings > Apps > 3D games on the PS4's GPU
  (WINEPS4_DXVK=0: WINEDLLOVERRIDES gives programs Wine's own again). RADV's shader cache in
  /data/WinePS4/shadercache (MESA_SHADER_CACHE_DIR).
- A frame costs a GPU wait and a copy through the desktop's socket (8 MB at 1080p): a first path,
  to see games at all; sharing the frames' memory with the desktop is the next one.

## Steam closed and the app froze: memory, not the 7 processes (v00.59, 2026-11-05)

v00.58 (logs/v00.58): Steam's window came and went, then the app froze. The app's direct memory
(4.6 GiB, shared by all its processes) ran out at 100.8 s ("direct memory used up, 304 MiB left"):
Steam's web helper died of it (0xE0000008), winedbg could not start (crash.log: virtual_init, an
anonymous mmap failed and MAP_FAILED was used, fault 0xfffff), and at 139 s every process stopped
at once: the processes were still there (klog), nothing logged. The desktop writes the PS4's input
into a pipe the wineserver reads, and the pipe's write end blocked: a server that stopped reading
froze the desktop with it. Across versions: v00.55 never ran out (Chromium was told nothing was
free and stayed small), v00.56 and v00.58 did (told the truth since v00.56, it grew), and Steam
started hardwareupdater.exe twice and conhost.exe in local slots (the pool of the processes
outside the 7 had 146 MiB left: its error reporter, restarted after each assert, held 64 MiB of it
each time). Each local process maps a 256 MiB C library heap of direct memory at its start, used or
not. No Vulkan or DXVK ran: v00.58's user.reg defaults were written with single backslashes (a
heredoc halved them), so its DLL overrides went into top-level keys "SoftwareWineDllOverrides".

The 7 processes the PS4 runs for an app are not what failed: processes past them have run outside
the app since v00.51. Several Windows processes in one PS4 process ("a lightweight kernel") would
not help: Wine gives each Windows process its own address space and ntdll, and the memory they need
is the same in one process or seven.

v00.59:
- Program processes' C library heap: 64 MiB, and 64 MiB more at a time as it fills (8 at most;
  ps4-kit a306bf5's overflow_direct_max), not 256 MiB each.
- A new program starts outside the 7 first while the app's free direct memory is under 384 MiB
  (ps4_spawn_desk.c, ps4_vm_direct_free): it takes the system's pool instead.
- Chromium's browsers are told of the app's free memory less 1 GiB (ps4_vm_set_memory_margin),
  and start with --enable-low-end-device-mode.
- Left out: Steam's steamerrorreporter(64).exe and hardwareupdater.exe.
- The desktop's input to the server never blocks (server/ps4_input.inc): dropped while the pipe is
  full, said once after 5 s, with the desktop's threads in hang.log when the hang report is on.
- user.reg's keys with their backslashes doubled again (tested on the PC on the console's user.reg),
  v00.58's misnamed keys removed: DXVK's overrides apply now.

## The app closed: program heaps in the PS4's own pool (v00.60, 2026-11-05)

v00.59 (logs/v00.59): Steam opened, asked to install its service, and the PS4 closed the app
("Failed to create the system memory", AppCrash 0xa002008f, as in v00.53). Every program's heap said
"dlmalloc on 128 MiB of system flexible memory": ps4-kit's direct-first heap never tried a size
under 256 MiB, so v00.59's 64 MiB direct heap was skipped and each program took 128 MiB of the
system's pool instead, the one the PS4 itself and the processes outside the 7 live on. services.exe
(outside) could not make its threads ("RPCRT4_new_client failed to create thread, error 8"), so
Steam could not open the service manager ("BOpenSCMgr failed (GLE 1726)") and offered to install
its service; then the pool ran out for good. (v00.58's misnamed user.reg keys were removed and
DXVK's overrides added, as meant. Crash Bandicoot ran 6 s and ended, DXVK never loaded: no
dxgi/d3d11 logs.)

v00.60:
- ps4-kit bb4a45c: a direct_max under 256 MiB is tried as the main heap itself.
- Program processes never take the system pool (system_pool_max 0): one with no heap fails alone;
  their automatic arenas 2 MiB, 6 at most.

## Iron Snout's "Invalid platform", and programs' sound (v00.61, 2026-11-06)

v00.60 (logs/v00.60): Steam signed in and downloaded Iron Snout (32-bit); launching it said "Invalid
platform" (Steam's console_log: CreatingProcess, then AppError_29). IronSnout.exe has a shared
writable section (.mydata, 8 bytes at 0x71b000: a one-instance counter). wineserver copies such
sections into a temp file with pwrite, and since v00.57 that file is anonymous shared memory, which
the PS4's kernel (FreeBSD 9) takes no read, write or pwrite on (ESPIPE): the image failed with
STATUS_INVALID_IMAGE_FORMAT, which a Windows program sees as an .exe for another platform. ntdll
could not have mapped it either: a 4 KiB section in one of the PS4's 16 KiB pages, other sections in
the same page ("unaligned shared mapping not supported"). The same log: no audio driver at all ("No
driver from pulse,alsa,oss,coreaudio"), Steam's "Unable to set default socket options, error 10022"
still there though no option do_setsockopt sets was refused, 4000 of its 6000 lines Chromium's and
Steam's stub messages, and two processes that died starting (virtual_init's anonymous mmap failed,
fault 0xfffff, as in v00.58: direct memory was down to 1.3 GiB at the end).

v00.61:
- wineserver writes a shared section's data through a mapping of the shared memory when pwrite is
  refused, and grows shared memory with ftruncate (grow_file: the session mapping's growth too, which
  v00.57's shared memory had broken the same way).
- ntdll gives a shared section that does not fill 16 KiB pages of its own a private copy, like .data:
  its data is not shared between processes (a one-instance counter reads 0 in each).
- A program that does not start is in wine.log with its status ("wineps4: starting ... failed").
- Sound. wineps4.drv is also Wine's audio driver: mmdevapi loads it as "ps4" (user.reg's
  Software\Wine\Drivers, Audio), and its unix call table is audio.c's (mmdevapi's 37 calls, then the
  display driver's init at 37). A WASAPI stream (DirectSound, winmm's wave out, XAudio2 and Media
  Foundation are on WASAPI) keeps its buffer in the program's memory, as wineoss does, and its timer
  copies what was written into a ring in shared memory, 50 ms ahead at most (port/include/ps4_audio.h);
  the ring's descriptor goes to the desktop over /data/WinePS4/.audio. The desktop's mixer
  (port/ps4_audio_desk.c) takes 256 frames of each running stream every 5.3 ms, folds its channels to
  stereo, interpolates its rate to 48 kHz, applies its volumes and plays the sum through one
  sceAudioOut port (16-bit stereo, the system user). Mix format 48 kHz float stereo; any rate from 1 to
  384 kHz, 1 to 8 channels, 8 to 32-bit PCM and float taken as they are. No capture endpoint, no MIDI
  devices. A PC simulation of the ring's two sides (scratchpad) played in order without gaps with the
  program's timer up to 30 ms late, and after Stop/Reset/Start. Settings > Diagnostics > Audio log.
- Steam's 10022, the suspect: SIO_KEEPALIVE_VALS failed as a whole when the kernel refused
  TCP_KEEPIDLE (FreeBSD 9 may not have it); keepalive now stays on at the kernel's timing. Refusals of
  that, TCP_KEEPINTVL, SO_KEEPALIVE and IPV6_V6ONLY (neither goes through do_setsockopt) are logged.
- WINEDEBUG leaves out the fixmes of manipulation, dwmapi, appbar, media and bcrypt unless set
  (Settings > Diagnostics > Wine debug messages sets it).
- Settings > Diagnostics > Performance log: every 10 s, each process's share of the CPU, the desktop's
  drawing time and the direct memory free, for "heavy and slow" next time.

## The freeze 100 s into Steam (v00.62, 2026-11-06)

v00.61 (logs/v00.61): the user started Steam 210 s after the app and the app froze about 100 s later,
no game started. wine.log stops at 313 s: Steam's lines (a few a second, no burst), the desktop's
open-files line due at 315 s and the Performance log's due at 320 s never came, so the whole desktop
process went quiet at once, not one program. Nothing before it: direct memory 1776 MiB free, the
desktop drawing at 14 ms a frame, Steam's web helper at 36%. crash.log was v00.60's (no crash), and
the kernel's log had moved on to another app before it was read. No v00.61 change had run that could
be it (no audio stream, no shared section, no failed start). What is new for the desktop's loop is a
line on stderr every 10 s (the Performance log) and ps4_process_list (the spawner's lock); and every
process's stderr, the desktop's threads and wineserver's included, is one pipe that one thread empties
into wine.log and the Terminal: if that thread stops, everything that writes a line stops with it.
Also seen: the kernel refuses TCP_KEEPIDLE/TCP_KEEPINTVL (level 6, options 256 and 512, "Protocol not
available"), now taken as done, yet Steam's 10022 asserts stayed (65): another call fails.

v00.62:
- Settings > Diagnostics > Freeze report (on): the desktop's loop and the log thread each move a count;
  10 s without (the log thread with output waiting in its pipe) puts the stack of each of the desktop's
  threads into hang.log (the desktop's loop, the log thread, wineserver, the spawner's monitor and
  broker, the display's and the mixer's threads registered for it) and says so in wine.log, written
  straight to the file; with wineserver's requests in the last 9 s. Once a stand, three at most.
- Nothing waits for the log pipe: its write end is non-blocking (a line that does not fit is lost;
  Wine's NtWriteFile polls and retries, so programs' console output is not); the log thread hands the
  Terminal its text under a lock of its own, never the one the desktop's loop draws with; the
  Performance log writes straight to wine.log and adds the pool outside the 7; the spawner writes its
  lines after letting its lock go.
- Settings window 1000 high (10 switches).

## Iron Snout's Direct3D 11, the second freeze, quick frames, shortcuts (v00.63, 2026-11-06)

v00.62 (logs/v00.62, Steam's logs in steam/): Iron Snout started from Steam at last (v00.61's shared
section fix: "AppID 424280 adding PID 772 as a tracked process", the section's private copy in
wine.log), DXVK found the GPU, then "vkMapMemory2EXT failed: -5" and "Failed to create D3D11 device:
Failed to map Vulkan memory": a 32-bit process maps every Vulkan memory below 4 GiB with
VK_EXT_map_memory_placed (win32u), and ps4-kit's RADV refused every placed map (its PS4 path returned
NULL for a fixed address). Every 32-bit game on DXVK. 100 s later the desktop froze: the freeze report
fired ("the desktop's loop still for 10 s, the log thread for 0 s (reading, 0 bytes waiting)", so not
the log pipe), and its dump wrote nothing: it began with fopen (malloc), and stdio kept the rest until
fclose (a user closing the app by then loses it all). Performance log: the desktop's frame 12-14 ms
whenever anything of the screen changed, and every pointer move copied the whole 8 MiB scene to the
screen; Steam's web helper 0.5-2.5 of the 7 cores.

v00.63:
- ps4-kit gpu 941b771 (Mesa patch 0030): placed maps: the buffer's direct memory mapped once more at
  the application's address (sceKernelMapDirectMemory, fixed), back to a reservation on unmap and on
  destroy. win32u (Wine ef060f4) only reserves the placed range on the PS4: committed pages are backed
  with direct memory (and zeroed) at once, which the driver's mapping then covers: a whole DXVK chunk
  (up to 256 MiB) wasted for each.
- The freeze report's dump: no stdio, no malloc, the thread table without its lock, SIGXCPU by the
  kernel's thr_kill, hang.log opened by a system call (FreeBSD's flags: the C library's headers have
  Linux's) and written a line a thread, 200 ms for each; the report says the desktop's heap use. The
  Performance log too ("the desktop's heap N of M MiB filled").
- Quick frames: when only programs' pixels changed (winwindows tracks each window's changed rect, and
  whether any window came, went, moved or was raised), and they lie in a window's own part (below its
  title bar, inside its frame and bottom corners, above the taskbar unless full-screen) with no other
  window or its shadow over them, and nothing of the desktop's is open over the programs (menu, Start,
  dialog, toast, copy, dragged files, a desktop window on top), they are copied into the scene as they
  are (winwin_patch) instead of the scene being drawn again. The screen's two buffers each keep what
  they lack of the scene (all, or rects) and where the pointer was drawn: a frame copies only those, a
  pointer move over an unchanged scene two small rects. The Performance log counts the quick frames.
- Shortcuts: "Create shortcut on the desktop" in Files' right-click menu (anything not already on the
  desktop) and on a program's taskbar button (its process's program): a Shell Link (.lnk: LinkInfo's
  local path, the working folder, as Windows writes one), named without .exe, "(2)" and on when taken;
  a .lnk or .url is copied. A shortcut to a folder opens Files there.
- Internet shortcuts (.url, Steam's games on the desktop): their IconFile's icon on the desktop and in
  Files (with the shortcut arrow), their name without .url; opened, a steam: address goes to Steam's
  steam.exe (it hands it to the Steam that runs, or starts Steam and then the game), any other to
  start.exe. A .lnk's icon location is used when it names one. Shortcuts are read once and again when
  they change (the desktop read every .lnk from the disk on every frame it drew).

## The freeze as a game starts, Steam in Big Picture (v00.64, 2026-11-06)

v00.63 (logs/v00.63): Iron Snout started from Steam (process 631, and x86launcher.exe, which ended at
81.48), and from about 82 s everything stood: Steam's processes wrote nothing more (their own hang
reports in hang.log, still running after 20 and 50 s, every thread in a system call), wineserver took
no request for 9 s, and the desktop's loop stood with its thread waiting for the windows' lock
(winwin_text_events). Steam's lines stopped first: wineserver stood first, the desktop after it. The
report fired at 93 s and its dump stopped after four of the desktop's threads: the fifth never
answered (v00.63 waited for it), or the dump stood itself (snprintf takes ps4-kit's stdio lock). Who
held the windows' lock, and where wineserver stood, is not known yet: v00.64 is made to tell.

v00.64:
- The freeze report after 6 s still. Its text and the dump are built without printf
  (port/include/ps4_line.h); each thread has 50 ms to answer ("no answer" else) and its line is
  written at once. It says who holds the windows' lock (the thread, and where it took it:
  WindowsLock in shell/winwindows.cpp) and, per thread, whether it is inside the heap or stdio
  (ps4-kit's per-thread depth counters, read by the signal handler on the thread itself).
- wineserver says where its thread is (Wine server/fd.c, request.c, trace.c): waiting for its
  programs, in a request (its name and the process that made it), on a file's event, running its
  timers. Its thread may stand where no signal reaches it; the report reads these instead. After the
  dump, the app's memory (direct, flexible, the pool outside the 7): asking the kernel may stand too.
- Steam in Big Picture: Settings > Apps, "Steam in Big Picture" (on by default;
  WINEPS4_STEAM_BIGPICTURE=0 off), applies when Steam next starts: steam.exe gets -gamepadui.
- Nothing of the desktop is drawn under a program's full-screen window (Big Picture, a game): no
  wallpaper, icons, desktop windows or taskbar, and what changes under it makes no frame (its damage is
  dropped). The desktop's own memory stays as it was; its drawing and the frames it copies go.
- 32-bit programs get 4 GiB (large address aware) as under Proton (PROTON_FORCE_LARGE_ADDRESS_AWARE,
  on by default there): Wine's ntdll, virtual_set_large_address_space (WINEPS4_LARGE_ADDRESS_AWARE=0
  gives a program the 2 GiB its header asks for).

What else of Proton fits the PS4 (not done): fast waits (Proton's fsync/ntsync: Windows' events and
mutexes waited on in shared memory, not through wineserver; FreeBSD's _umtx_op on shared memory could
do it), games' display modes (a game's resolution change scaled to the screen, FSR as Proton's
fullscreen hack has it), the controller as an XInput pad (Big Picture and games), wine-mono and
wine-gecko (.NET programs and launchers, HTML in programs), Media Foundation through GStreamer (games'
videos), vkd3d-proton (Direct3D 12: needs more of RADV on the PS4's GPU). Proton's steam.exe bridge
(lsteamclient) is not needed: Windows' own Steam runs here.

## The freeze again, from the kernel's side (v00.65, 2026-11-06)

v00.64 (logs/v00.64; user: "in big mode, it froze, not sure if the controller was supported"): Steam
in Big Picture ran 50 s (its sounds played), then Iron Snout started from it (process 653, 534.14),
x86launcher.exe came and went (654, 534.71 to 535.37) and from about 538 s everything stood: the same
order as v00.63's. Iron Snout's last line was its win32u at 535.25, before its window (no display
HELLO); v00.62's got to DXVK 6 s after that point, so this is earlier than Direct3D. The report at
544.46: wineserver 0 requests in 5 s, "now on a file's event" (outside any request), the windows'
lock free, the heap 51 MiB. Its dump: the log thread (read), the audio listener (poll) and the
display listener (accept) answered; two threads never did (most likely the desktop's loop and
wineserver's, by the table's order); then the dump itself stood before the next thread, and the
memory line after it was never written. Threads that don't answer a signal wait in the kernel. The
user closed the app before 20 s, and the Hang report is off by default: no program wrote anything.
klog (GoldHEN's, read after) held nothing of it. The controller: programs see none. winebus is not
built (its root device's Service is taken out at start), and the pad only moves the desktop's pointer.

v00.65:
- port/ps4_kstate.c: where the kernel has each thread of the app, without a signal: __sysctl
  kern.proc.pid with threads (FreeBSD 9's kinfo_proc, 1088 bytes, read at its offsets: state, wait
  message, kernel lock name, seconds asleep, run time, thread name). A line a thread into hang.log, a
  line a process into wine.log ("wineps4: kernel: the desktop (pid N, M threads): 30 umtxn, 9 select,
  ..."). The desktop asks at a freeze on a thread of its own (the signals' dump and it don't wait for
  each other), for itself and every program it started (their pids and names in the heartbeat page).
- /data/WinePS4/.heartbeat: a shared page with the desktop's loop count, wineserver's request count,
  the app's processes and their names. Every local and outside process looks at it each second from
  its stats thread; the first to see the loop still for 10 s, when the desktop's own report didn't
  get through, asks for every process of the app (asking wires the asker's buffer, which takes its
  address space's lock: a desktop whose address space stands can't ask for itself). Off with the
  Freeze report.
- The dump's signal handler takes its stack's bounds from the thread table (pthread_attr_get_np at
  registration) instead of asking the kernel, which may be what stands.
- The desktop's threads are named (desktop, log, wineserver, freeze watch, kernel report, display,
  display client, audio, audio mixer, spawn monitor, spawn broker, reaper, files; stats in programs),
  so the kernel's view says which is which.

## The cause: the app's flexible memory runs out (v00.66, 2026-11-06)

v00.65 (logs/v00.65, with the PS4's kernel log captured live: klog.txt): the same freeze, 6 s after
Iron Snout started from Big Picture. The kernel report got nothing: kern.proc.pid with threads is
ENOENT on the PS4 for every process. The signals' dump stood after four threads again. The kernel log
says why. ps4-kit logs the flexible memory free as each process starts its heap, and for the local
processes it is one pool that falls as they start and comes back as they end: the desktop 395 MiB,
wineboot 306, explorer 251, then 741 after wineboot ended, steam.exe 739, steamwebhelper.exe 677, Iron
Snout 222, x86launcher.exe 169. SceShellCore's FMEM table had the web helper at 356 then 465 MiB (64
GiB of address space: Chromium's), steam.exe about 147, the desktop 86, Iron Snout 79 while loading.
The pool is about 1 GiB at most (448 MiB when the app started, more as the PS4 had it), the app's
direct memory 4608 MiB with 1.4 GiB of it free. The PS4 doesn't refuse a page when the pool is gone:
the thread that touched it waits in the kernel, and one after another every process of the app stood
(threads that answer no signal, a dump that stands on its own stack's next page). v00.63's and
v00.64's freezes came at the same point. In a local process the VM layer already backs Windows'
memory with direct memory; what takes flexible memory is every anonymous mapping outside it, shared
mappings (Wine's sections: Chromium's shared memory) and each process's own data (the binary's 12.6
MiB of data and bss, stacks).

v00.66:
- x86launcher.exe runs outside the 7 (Steam's helper as a 32-bit game starts: half a second, 53 MiB
  of the pool at the worst moment).
- The memory guard (Settings > Diagnostics, on): four times a second the desktop reads the pool's
  free size; under 192 MiB it tells who holds it, under 96 MiB it ends the web helper that holds the
  most (steamwebhelper.exe, epicwebhelper.exe, qtwebengineprocess.exe, msedgewebview2.exe,
  cefsharp.browsersubprocess.exe), which its launcher starts again, once in 30 s. Without printf or
  the desktop's locks; the toast after the kill.
- Each program's mappings every 5 s (sceKernelVirtualQuery: flexible ones; shared ones, neither
  flexible nor direct) in its stats; the Performance log says the pool's free size and its four
  largest holders, flexible+shared ("flexible memory 222 MiB free (the desktop 86+2 MiB,
  steamwebhelper.exe 300+165, ...)").
- The kernel report: the pool's free size first, and once the forms of kern.proc this kernel answers
  (pid_td, pid, all, proc) with their errors or sizes.

Next, by what the census shows: Wine's sections in direct memory shared between the app's processes
(the pool's largest part if Chromium's is shared memory), or the app's flexible size in the
executable's process parameters (sceKernelFlexibleMemorySize; ours asks nothing, SDK 4.508, so
shadPS4's loader would also drop the extended memory region).

## Iron Snout reaches Direct3D, and a freeze the guard didn't see (v00.67, 2026-11-06)

v00.66 (logs/v00.66, Steam's logs in steam/; klog in logs/v00.65/klog.txt, captured live): Iron Snout
got further than ever. Its window connected (113.68), DXVK found RADV, and Direct3D 11 failed as in
v00.62, now on "placed cpu map of bo 8 at 0x7310000 (0x8000 bytes) failed": the kit's placed map
(Mesa 0030) maps a buffer's direct memory a second time, which the PS4 refuses unless the process
turned direct memory aliasing on (sceKernelEnableDmemAliasing; shadPS4's turns off the kernel's check
that the memory isn't mapped already). The memory guard warned at 184, 181 and 191 MiB free (the
largest holders: steamwebhelper.exe 229 to 456 MiB flexible, steam.exe 126, IronSnout.exe 53 to 100,
explorer.exe 67, the desktop 94 to 101; nothing "shared": VirtualQuery calls sections flexible, or
there are none). x86launcher.exe started among the 7 anyway: the pool outside had 247 MiB, under the
256 it needs. Then at 139 s everything stood, 250 MiB free at the last look (130 s): wine.log ends at
138.95 and Steam's console_log at the same second (its lines every 3 s stop); no freeze report, no
guard line, no program's report. The PS4 had the app running for the next ten minutes (no exit in the
klog), and GoldHEN's FTP read every file. The heartbeat page, read over FTP, stayed at loop count
14960, told 0, watcher 0: the desktop's loop, its freeze watch and every program's stats thread had
stopped. The freeze watch stored into that page each second, and a file's page that was written back
faults on the next store: a fault that waits stands with everything else.

v00.67:
- ps4-kit Mesa patch 0031 (kit 53cf427): a placed map turns the process's direct memory aliasing on
  first (sceKernelEnableDmemAliasing, its result logged once); a failed one says the kernel's error.
- No heartbeat page (no form of kern.proc with threads answers on the PS4: the programs' watch had
  nothing to tell); kern.proc's forms probed as the desktop starts.
- The freeze watch, the kernel report and the memory guard touch their stack pages as they start.
- Seen without a signal: the desktop's loop marks its phase (reading the controller, the system
  keyboard, the programs' output, starting a program, windows and input, the performance log,
  drawing, presenting, the pointer, idle), and threads mark the memory call they are in (the memory
  layer's mmap, mmap (shared), munmap, mprotect, madvise; wineserver's shared memory for a section).
  The freeze report's line says the loop's phase and every thread in a memory call for a second or
  more.
- A program with 192 MiB of flexible mappings or more tells what they are once a minute, by name,
  memory type, protection and kind ("wineps4: memory: steamwebhelper.exe's flexible mappings ...").

## The keyboard for games, the web helper's crash, windows over Big Picture (v00.68, 2026-11-06)

v00.67 (logs/v00.67, Steam's logs in steam/): Iron Snout ran. DXVK 3.1.1 made its Direct3D 11 device
on RADV (feature level 11_1; "radv/ps4: direct memory aliasing on (0)": the placed maps worked), its
1760x990 swapchain flipped 60 times a second and the desktop drew 60 frames a second. The user: not in
full screen, no input from the keyboard, Big Picture reopened when the game opened.
- The keyboard: libSceIme's keyboard read every press, and the keyboard log said where they went: "0
  to programs (the top one: Iron Snout) ... 2 not sent (PS4 + Keyboard mode)". Settings' default
  keyboard mode (desktop.ini: keyboard=ps4) gave a USB keyboard's keys to the desktop's windows and the
  PS4's keyboard dialog only; programs got text through the dialog.
- Big Picture: Steam's web helper (process 734) crashed 3.4 s after the game started: "Unhandled page
  fault on read access to 0000000000001000 at address 000000FBF39C3833 (thread 0320)", just as that
  thread's sound stream stopped (AvRevertMmThreadCharacteristics: Chromium's WASAPI thread ending). A
  read at 0x1000 is PartitionAlloc freeing a pointer of the first 2 MiB (super page 0's metadata page),
  as v00.57's read at FFFFFFFFFFE01000. Wine's debugger came up: winedbg.exe (739) and its console's
  conhost.exe (740), two of the 7 processes and 58 + 67 MiB of flexible memory (the console stayed to
  the end), its trace in that console window, not in wine.log. The web helper ended 6.6 s after its
  fault; Steam started it again (741, at 495 s) and its Big Picture window came over the game. At
  524.96 the memory guard ended it (93 MiB free) and Steam didn't start it again.
- Full screen is the game's own setting: AppData\Local\IronSnout\ironSteam.ini has fullScreen=
  "0.000000" (GameMaker, data.win; it chose a 1760x990 window). The display driver gives one mode
  (1920x1080, 60 Hz); win32u adds lower virtual modes and takes a change of mode without scaling.
- The desktop kept full-screen windows over all the others (stacked()): a windowed game started from
  Big Picture would have stayed under it.
- The memory breakdown: steamwebhelper.exe's flexible mappings were 223 MiB in 631 read-write ones
  named after their caller, map_file_into_view's ps4_vm_mmap (0x6005a2b5): MAP_SHARED mappings of an
  fd, wineserver's sections in shared memory (ps4_anon_shm), Chromium's shared memory; 34 MiB in 35
  read-only ones; "executable" 37 MiB is the eboot's text. Sections in direct memory would leave the
  flexible pool to the rest.
- kern.proc's forms here: pid_td fails (ENOENT); pid, all and proc answer (records of 1096 bytes).

v00.68:
- A USB keyboard types into the program with the focus, as on a PC; the keyboard mode setting is gone
  (Settings > Bluetooth & devices says how it works). The desktop's own windows, menus and dialogs take
  its keys when they are in front (not when a program's full-screen window covers them), the PS4's
  keyboard dialog while it is up. Alt+Tab brings the next program window to the front (Alt+Shift+Tab
  the one before; the Tab isn't sent, as Windows keeps it). The PS4's keyboard doesn't open by itself
  for a text field while a USB keyboard is connected. The keyboard log counts Alt+Tab's switches.
- Program windows stack as they were shown or raised, full-screen ones too. The active window, when it
  is full-screen, goes over the taskbar with what is over it (its menus, tooltips); a window raised
  over a full-screen one is over it, and the taskbar over both.
- Wine cff9836 (kernelbase's UnhandledExceptionFilter): a crash's trace in wine.log, "wine: <the
  fault> (thread T), in module+0xoffset: the program ends (Settings > Diagnostics > Crash trace)",
  its registers and up to 24 calls (x64 by unwind data, x86 by frame pointers), each as
  module+0xoffset (the module file's name from wineserver, else its exports' name, else its base).
  The program ends at once (EXCEPTION_EXECUTE_HANDLER): no winedbg, no console. Settings > Diagnostics
  > Crash trace (WINEPS4_CRASH_TRACE=0: Wine's debugger as before). kernelbase.dll built in the host's
  WoW64 tree (x64 and x86) and copied into install/wine-wow64.

## Programs' shared memory in direct memory (v00.69, 2026-11-06)

Made while v00.68 was being tested (no log of it yet). v00.67's census: 223 MiB of the web helper's
flexible mappings were Wine's sections (wineserver's shared memory objects, ps4_anon_shm: Chromium's
shared memory), which come out of the flexible memory the local processes share (about 1 GiB), while
the app's direct memory had 1.1 to 1.4 GiB free.

v00.69:
- Wine 8c96b86 (server/mapping.c, fd.c, protocol.def; ntdll's virtual.c): an unnamed section that a
  local process makes (not SEC_RESERVE, 256 MiB at most) gets its memory from the app's direct memory,
  allocated and zeroed by wineserver in the desktop (port/ps4_wine_vm.c ps4_section_alloc). Its fd is
  a shared memory object of no size, for wineserver's bookkeeping, and holds that memory: it goes back
  to the app 2 s after the fd ends (a server timeout: the last view's munmap comes after its
  unmap_view). get_mapping_info's reply says where (direct_offset, direct_size; protocol 931), and
  virtual_map_section maps a view from there (ps4_vm_map_section: sceKernelMapDirectMemory over the
  view's reserved pages, which the VM layer then leaves to the kernel); a copy-on-write view gets a
  copy in pages of its own; a view off a 16 KiB boundary is refused. Named sections (another process
  opens them, maybe one outside the 7), SEC_RESERVE ones, those of processes outside the 7 (they map no
  direct memory: v00.42) and every one while the app's largest free run of direct memory is under 640
  MiB plus its size stay shared memory.
- Whether a process may map direct memory another one allocated wasn't known. The desktop writes a
  token into a page of direct memory (WINEPS4_SECTION_PROBE: its offset and the token); each local
  process turns its direct memory aliasing on, maps that page as it starts (after READY) and reads it,
  and the first that reads the token writes back. wineserver puts sections in direct memory only
  after that. wine.log says which: "sections: the desktop's direct memory maps here", or "does not map
  here (the kernel's error)", or "maps here but reads otherwise"; then "sections: the first in direct
  memory", "the app's direct memory is down to N MiB" (and "in direct memory again"), and any view a
  process could not map.
- The Performance log's direct memory figure says what sections hold of it ("; sections in it N MiB
  (count)").
- Settings > Diagnostics > Direct shared memory (WINEPS4_SECTIONS_DIRECT=0: shared memory as before;
  read as WinePS4 starts). The Diagnostics page is in two columns: with 12 switches one under the
  other, Crash trace (v00.68) was under the taskbar and Memory guard half under it.
- To read in its log: the test's line; the census's flexible holders (steamwebhelper.exe should lose
  most of its 223 MiB of flexible mappings); the memory guard's warnings; any view not mapped. If the
  PS4 comes down as the app is suspended with sections mapped in several processes, the switch turns
  it off.

## v00.69's run: the freeze as a game closes; the app's GPU address space freed at start (v00.70, 2026-11-06)

v00.69 RAN (logs/v00.69 with klog.txt and the user's clip iron-snout-clip.mp4, 4.5 min of Steam and
Iron Snout saved before the game was closed): Iron Snout played (windowed over Steam's store page);
closing it froze the app. The section test failed in every local process: "the desktop's direct
memory does not map here (0x8002000d, aliasing 0)", so sections stayed shared memory (v00.68's
behaviour).

- The freeze: process 818 (Iron Snout) ended at 352.12 with no exit code (its control socket closed
  first; the desktop's sceSystemServiceKillLocalProcess caught it in its exit). About 1.3 s later the
  desktop's loop stood in "presenting the pointer" (present(): the copy into the screen's
  write-combined direct memory, the flip's status and submit) and wineserver in create_event from
  steam.exe (only memory there: no ntsync device, no file); both, and a third thread, never answered
  the dump's signal = waiting in the kernel. The freeze watch then never wrote its last line, which
  starts with ps4_vm_direct_free(), a bare sceKernelAvailableDirectMemorySize: it stood in a direct
  memory query too (v00.64's "memory line never written" was the same). The kernel's log shows the
  app's exit dmem bookkeeping ("dmem_handle_vmspace_exited ... app_maps_count 5 -> 4") and nothing
  else; the app closed normally from the PS4 menu afterwards.
- The cause found in the kernel's log: 0.5 s into EVERY session since v00.50, the budget probe's vfork
  child (budget_set 571, then exit, no exec) ended on the desktop's shared address space: "[KERNEL]
  dmem_handle_vmspace_exited pid: 808, ptype=2, <the desktop's own map>->pt_loaded is TRUE", then
  "gbase_free_vm_space_2 has mapped memory vmid:1" - the line a game's last process prints as the game
  closes. The app's GPU address space (vmid 1, which the desktop's screen buffers and every program's
  RADV memory live in) was freed while the app ran on in it; its own end then found "gbase_free_vm_
  space_2 no vm space. vmid:1 / gbase_gvmsw_close free_vm_space error / release_vmid error:22" (every
  WinePS4 session's end in the klogs, never another title's). The freezes as a program's process ended
  (v00.68's 776, v00.69's Iron Snout; also v00.63-65 after x86launcher) are most likely that freed
  space being torn down again. The outside processes' vfork children exec at once and leave no such
  line.
- v00.70: no budget probe (port/ps4_wine_port.c says why: a vfork child must exec, never end on its
  own); the Budget log line stays. To check in v00.70's klog: no "gbase_free_vm_space_2" as the app
  starts, "has mapped memory" (not "no vm space") as it closes, and no freeze as a game ends.
- v00.69's sections stay off unless asked (WINEPS4_SECTIONS_DIRECT=1; Settings > Diagnostics > Direct
  shared memory now says the PS4 refused it): no test page, no aliasing turned on in every process.
- The freeze report, in case anything still stands: the kernel's view from kern.proc.all (a record a
  thread of the system, 2.25 MiB of flexible memory the desktop maps), its layout found in the kernel
  report thread's own record as the desktop starts ("kernel: kern.proc.all N records of 1096 bytes;
  this thread's: pid at, thread id at, name at ... (FreeBSD 9: 72, 600, 394), state 2 (running: the
  layout holds)"), every thread of the desktop and of each program it started with its name, state,
  wait message or kernel lock; the memory probe: five threads that, at a freeze, touch an old page of
  the desktop's heap, the screen, the direct memory query, a new page of flexible and of direct memory,
  and the report tells which answered within 2 s and which stood; thread names in both signal dumps
  ("-- thread 109913 'desktop': no answer"); the freeze watch's last line without the direct memory
  query; a process's end names its program ("process 818 (IronSnout.exe) ended (no exit code)").

## v00.70's run: CPU starvation, not memory; the GPU address space the desktop must free (v00.71, 2026-11-06)

v00.70 RAN (logs/v00.70; the klog in logs/v00.69/klog.txt from line 13755; user: "It froze"): the app
froze about 9 s after Iron Snout started from Steam (not as it closed this time), and v00.70's freeze
report told why:
- The memory probe answered everywhere in 0 ms (heap, screen, direct memory query, new flexible and
  direct pages): no memory stood. The kernel's view: the desktop's loop ('desktop') and the audio mixer
  "running" (ready) in both reports, 44 s apart, with the same CPU time (7.44 s, 0.23 s): ready and
  given no core; wineserver ran 0.09 s in those 44 s (55 s in the 105 before). Steam's web helper had
  20 threads ready, six of them on six cores with 48-51 s of CPU each (Chromium drawing its pages on
  the CPU: --disable-gpu, its raster threads), and Iron Snout's main thread 49 s on the seventh. The
  PS4 runs an app's threads by priority alone, with no turns among threads of one priority (ps4-kit's
  notes); every WinePS4 thread had the system's 700. The signal dump's "no answer" threads of v00.63
  to v00.69 were threads that never got a core: v00.69's freeze after closing the game was most
  likely Big Picture coming back and its raster threads taking the cores.
- v00.70's "root cause" was wrong, and removing the budget probe broke the game's GPU: "gc_open.
  Can't open GPU VA space. ret:-2142502909(0x804c0003)", "radv/amdgpu: failed to initialize device".
  The app has one GPU address space (vm#1) and the PS4 gives it to the app's first process, the
  desktop; the probe's vfork child (budget_set 0, then exit on the desktop's address space) freed it
  ("gbase_free_vm_space_2 has mapped memory vmid:1" = freed while the desktop's screen buffers were
  still mapped for the GPU), and the game's RADV then got it. The desktop's screen goes on without it.
  A program that ends frees it quietly (no line). The app's end then logs "no vm space" and
  gvmsw_close errors, which do no harm.

v00.71:
- Priorities (port/include/ps4_prio.h; ps4-kit: ps4_kit_set_new_thread_priority, a priority ps4_thread_
  entry gives each new thread, ps4_kit_set_thread_priority, ps4_kit_thread_priority): the freeze watch,
  its kernel report and memory probe 300, the desktop's audio mixer 450, wineserver 600, the desktop's
  loop and its other threads 640, programs 700 (set as a program process starts, before Wine starts
  threads), launchers' web helpers (steamwebhelper, epicwebhelper, qtwebengineprocess, msedgewebview2,
  cefsharp) 760, below the games. wine.log: "threads' priorities (256 highest, 767 lowest; the desktop
  started at N): ..." and "process N: a launcher's web helper: below the games (priority 760)".
- The app's GPU address space freed for the programs on purpose (ps4_release_gpu_space: the v00.69
  probe's code, always run, not under Budget log): "GPU: the app's GPU address space freed for the
  programs (...)".
- No Big Picture: Steam starts with no -gamepadui; the Settings > Apps card is gone.
- The freeze report's kernel view gives each thread's priority fields ("pri a/b/c/d": the 8 bytes after
  the thread id as 16-bit numbers; FreeBSD 9's struct priority is 4 bytes there), and the calibration
  line says how the kernel report thread's own priority (300) reads there.
- To check: the priorities line; Iron Snout's RADV starting ("+++ num clients 2" in the klog); no freeze
  when a game starts or closes; Steam's window instead of Big Picture.

## The GitHub issues: controllers and the mouse in games, memory, threads (v00.72, 2026-11-30)

The public repository's issues (#1-#21, 2026-11-13 to 11-28) asked mostly for the controller in games (#13, #16,
#17, #19), the mouse in games (#2, #21), the pointer's size and speed (#5, #6, #19), the screen's area (#20), an fps
counter (#3) and a way to remove the data folder (#10, #11); Steam froze while installing (#1, #10, #15), Fightcade 2
could not make its temporary folder (#9), LEGO Batman 2 stood at a black window (#12).

v00.72:
- **Controllers for programs** (Wine: dlls/winebus.sys/bus_ps4.c, in SDL's place in the unix call table): the desktop
  serves each signed-in user's DualShock 4 (up to four, port/include/ps4_pad.h) at /data/WinePS4/.pad; winebus's PS4
  bus makes each an Xbox 360 HID gamepad (045e:028e, is_gamepad, hid_device_add_gamepad + haptics, SDL's button
  numbers), which xinput, dinput, Windows.Gaming.Input and raw HID read; rumble comes back (scePadSetVibration).
  winebus's root device gets its Service value back (trim_windows_startup's startup_line_edits, tested on the
  prefix's system.reg); it keeps a winedevice.exe of its own as upstream (group WinePlugPlay: one that stood would
  hold MountMgr's drives if they shared it), outside the 7 on the small image.
- **Game mode** (shell/desktop.cpp update_game_mode, as OrbisWeb gives a page that reads gamepads the controller):
  a program that opened a controller (ntdll NtCreateFile of \??\HID# or \??\WINEXINPUT#, STATS_CONTROLLER in its
  stats message) gets the controllers while its window is in front; launchers (Steam, ...) and the desktop's windows,
  menus and Start keep the pointer. L1+L2+R1+R2 held 0.5 s gives the program in front the controller or the pointer
  (remembered in desktop.ini, Settings > Bluetooth & devices > Forget); a program given it that opened none gets it as
  keys and the mouse (game_keys: #13's layout). Settings > Bluetooth & devices > Controller: Automatic, Pointer,
  Programs. Outside game mode the controllers stay connected with nothing pressed.
- **The mouse in games** (#2, #21): the wineserver's cursor (position, ClipCursor's rect, SetCursorPos count) is read
  by the desktop (ps4_server_cursor, server/queue.c); a program in front that clipped the cursor, or hid it over its
  window, gets the mouse as a PC's (PS4_INPUT_MOUSE_BY: relative, so raw input gets the movement at the screen's edge,
  the clipping keeps the cursor in) and the pointer is where Windows has it; elsewhere a program's SetCursorPos moves
  the pointer. Programs' cursors (wineps4.drv cursor.c, PS4_DISPLAY_CURSOR): hidden, one of Windows' (the desktop's
  shape: arrow, I-beam, resize arrows) or the program's picture (sent once per cursor).
- Settings: left stick and touch pad speed, pointer size (4), the screen's area (the PS4's Display Area setting by
  default, sceSystemServiceGetDisplaySafeAreaInfo, or 100-85%: the scene scaled into it at present, bilinear),
  Remove WinePS4's files (Settings > System: every program ended, /data/WinePS4 deleted without following links,
  the app closes; FTP clients follow dosdevices/z:), the frame counter (DXVK_HUD=fps, a "live" variable every new
  process gets from the desktop: ps4_spawn_desk.c live_env). env_set also sets the desktop's own environment, so
  switches reach programs started afterwards without a restart.
- **wineps4-lite.bin** (app/CMakeLists.txt wineps4lite): the app without RADV/Vulkan, 21.8 MB in memory against the
  whole one's 44.2 MB (Mesa's whole archives: NIR's algebraic table 4.7 MB, u_format_tests 3 MB, ...). Every process
  maps its image whole into the memory the app's processes share (53 MiB each in v00.66's census); Windows'
  background programs, explorer, wineboot, Steam and web helpers start it (program_image_file; WINEPS4_LITE=0: off).
  FW 5.05 (#10) had 168 MiB left after two processes and 253 MiB outside the 7. Two static copy buffers (5 MiB of
  every process) are now malloc'd by the desktop.
- **Threads** (ps4-kit: ps4_kit_set_new_thread_policy / ps4_kit_set_thread_policy, ps4_guard_watch): programs'
  threads round robin (SCE_KERNEL_SCHED_RR, as the RPCS3 port's SPU threads: Windows' time slices; Settings >
  Diagnostics > Threads take turns); the kit's starvation guard in the desktop over every Wine process's threads
  (250 ms, 1 s ready with no core -> priority 480 for a pass: GoW Ascension's threads at 500 got the core the system
  shares, at 700 never; Settings > Diagnostics > Starvation guard). The kit's ps4_kstate_report collided with
  port/ps4_kstate.c's: ours is ps4_wine_kstate_report.
- TEMP and TMP are %USERPROFILE%\AppData\Local\Temp at every start (the packaged prefix, made on the PC as "shiro",
  pointed them at C:\users\shiro\..., which the console lacks: Fightcade 2's launcher, #9).
- Not changed, needs a log: LEGO Batman 2 (#12): its main thread spins in LEGOBatman2.exe+0x3E5293 while a thread
  made suspended around xaudio2's start (wait_suspend) never ran; the critical section messages are its idle job
  pool. Needs a run with WINEDEBUG=+seh,+loaddll,+server.

## v00.72's run: Steam out of memory, the controller bus reconnecting, no OpenGL (v00.73, 2026-12-01)

v00.72 RAN on .90 (logs/v00.72, v00.72b and Steam's logs in steam/; env.txt still had WINEDEBUG=+seh,+loaddll,+process
from 2026-11-01: wine.log 94 MB). User: "why did Steam close by itself", "why I get invalid handle".
- Steam closed: its console_log says "OUT OF MEMORY! attempted allocation size: 1035871 ... Fatal assert" 75 s
  after Iron Snout closed (steam.exe exit 1 at 1607 s, its service and web helper with it). wine.log: "direct
  memory used up (304 MiB left, 256 MiB kept for the app)" 17 times just before. The figure is
  sceKernelAvailableDirectMemorySize's: the LARGEST FREE RUN, not all that is free. It fell from 3376 MiB (desktop
  and explorer, at 20 s) to 2112 MiB with the same two running after Steam died: 1264 MiB less, in 64 MiB steps
  (the early processes 512, Iron Snout 320, Steam's 432); unknown yet whether lost (allocated and unmapped as a
  process ended) or only cut in pieces by a long-lived process's chunk. Steam itself takes ~1.6-2 GiB of it (as in
  v00.66-v00.70), Iron Snout ~730 MiB at its peak.
- "Invalid handle": Worms Ultimate Mayhem's Launcher.exe (AppID 70600) is a GLUT (OpenGL) program and WinePS4 has
  no OpenGL driver: Wine's wgl sets ERROR_INVALID_HANDLE when a DC has no GL driver; it exited with 1 in 4 s.
  Steam's own wined3d says "Failed to find a suitable pixel format". OpenGL would need a GL driver in wineps4.drv
  (Mesa's Zink over RADV, as OrbisWeb's WebGL does with EGL).
- The controller bus: "process 900's bus connected / left" every second, 2514 times: gamepad.cpp set O_NONBLOCK on
  the socket for the desktop's writes, and its reader thread's read then failed at once (EAGAIN), so the desktop
  dropped the bus; each time winebus removed and made the controllers again ("Failed to create child PDO,
  status 0xc0000035"). Steam still saw a controller (controller.txt "Opted-in Controller Mask ... 1000").

v00.73:
- gamepad.cpp writes with FreeBSD's MSG_DONTWAIT (0x80; OpenOrbis' MSG_DONTWAIT is Linux's 0x40 = FreeBSD's
  MSG_WAITALL) and leaves the socket blocking for its reader.
- ps4_vm_direct_total_free (port/ps4_wine_vm.c): all the app's free direct memory, from sceKernelDirectMemoryQuery
  (FIND_NEXT) over its allocations. A chunk is taken when a 64 MiB run is free and all that's free is over the
  chunk and the 256 MiB the app keeps (before: the largest run had to be). The Performance log and Task Manager show
  all of it free, the log the largest run too; each process's end says both ("direct memory N MiB free, the largest
  run M MiB").
- ps4_vm_give_back: as a program process ends (ps4_wine_exit, ps4_process_exit_now), the direct memory it holds and
  maps no more (pages Wine gave back, its last chunk's rest) is released (sceKernelReleaseDirectMemory per run):
  "wineps4 vm: process N gives back X MiB ..." (or that the kernel refused part).
- The memory guard watches direct memory too (once a second): under 512 MiB free in all, the web helper with the
  most of Wine's memory ends (its launcher starts it again), once in 30 s.
- To check: the end lines' two figures (lost or cut in pieces); the give-back lines; no "bus connected" after the
  first; Steam surviving a game's end.

## OpenGL (v00.74, 2026-12-01)

User: "Yes, start OpenGL" (after Worms Ultimate Mayhem's GLUT launcher said "invalid handle").
- Wine 11's win32u has an EGL driver of its own (dlls/win32u/opengl.c: pixel formats from EGL configs, contexts,
  pbuffers, framebuffer emulation); a display driver gives it a platform and window surfaces (winewayland's way).
  Its own fallback renders windows into FBOs that are never shown.
- Mesa: ~/wineps4-build/src/mesa-gl, branch wineps4-gl = the kit's ps4-kit (4f1149a: tessellation, flight recorder)
  + OrbisWeb's six Zink commits (Etterna/OpenCE Halo: Zink's Vulkan entry zink_ps4_vk_get_instance_proc_addr, a
  headless kopper surface, glthread cores, the tc fence-lock leak) + 26770d8 (OrbisWeb's uncommitted wisp-egl
  changes: surfaceless EGL falls back to Zink when there is no DRM device, static EGL and Gallium DRI, one RADV
  device per process, submitDone owed after the last submission, Zink use-after-free guards, Mesa thread stacks).
  scripts/build-mesa-gl.sh: -Dopengl=true -Degl=enabled -Dgallium-drivers=zink -Dvulkan-drivers=amd, static.
- wineps4.bin links that build's RADV + EGL/GL (as OrbisWeb's GPU web process: whole archives, libvulkan_util plain)
  in place of the kit's Mesa: 55.0 MB in memory (was 44.2). wineps4-lite.bin has neither (no table entry for
  libEGL.so.1: its processes have no OpenGL).
- port/include/config.h SONAME_LIBEGL "libEGL.so.1"; ps4_unixlibs.c gives eglGetProcAddress and eglQueryString (the
  rest through eglGetProcAddress); port/ps4_gl.c: zink_ps4_vk_get_instance_proc_addr (the kit's RADV), a
  kmsro_drm_screen_create stub, the _ZTH23_mesa_glapi_tls_Context stub. Programs get MESA_LOADER_DRIVER_OVERRIDE=zink,
  EGL_LOG_LEVEL=info and WISP_ZINK_LOG=1 (warning and 0 with Settings > Diagnostics > Vulkan log off).
- Wine 3de53b8: dlls/wineps4.drv/opengl.c: EGL_PLATFORM_SURFACELESS_MESA with force_pbuffer_formats; a window's
  drawable is an EGL pbuffer of its client area (made again on GL_FLUSH_UPDATED when the size changed, re-made
  current), front buffer mapped to the back; SwapBuffers reads the default framebuffer back (GL_BGRA, the program's
  read FBO, pack buffer and pack state saved and put back), turns it upright and sends it as the window's pixels
  (vulkan.c's present code, now ps4drv_present_pixels); a swap interval paces it to 60 a second. The rest is
  win32u's EGL driver.
- To check: the EGL lines in wine.log (EGL_LOG_LEVEL=info: the display, "zink"), a GLUT program's window, frames a
  second; wined3d (Direct3D through OpenGL, DXVK off) now has a GL too.

## v00.73/v00.74 stopped every program (v00.75, 2026-12-01)

v00.74 RAN on .90 (logs/v00.74; user: "steam gives error -1"): "direct memory used up (0 MiB free in all, the largest
run 4144 MiB)" for wineboot, explorer and steam.exe at their first allocation; each ended with no exit code. v00.73's
ps4_vm_direct_total_free summed sceKernelDirectMemoryQuery(FIND_NEXT) records and came to the whole of it: on the
PS4 the query lists free ranges too (or its record differs from shadPS4's). v00.75: the total from
sceKernelAvailableDirectMemorySize alone, asked again on both sides of each run found (at most 1024 asks; tested
on the PC against a simulated pool, 2000 random layouts of up to 450 allocations), and new_chunk never takes a
total smaller than the largest run. package.sh refuses an eboot older than the build's version (a failed build had
left v00.74's eboot, packaged as v00.75).

## Worms stood at "Running install script" (v00.76, 2026-12-01)

v00.75 RAN on .90 (logs/v00.75; user: "it says launching running install script but nothing happens"): Steam's
console_log stays at "LaunchApp changed task to RunningInstallScript" from 01:45:03; wine.log: "SteamService.exe left
out (it would take one of the PS4's 7 processes)" for "SteamService.exe /installscript ...WormsXHD\runasadmin.vdf
70600" (the v00.50 rule). In v00.72's run Steam gave up on it after 20 s and launched the game; this time Steam's
service was running (steamservice.exe outside the 7 since 179 s) and the launch stood. Also seen: Steam lists our
controller ("Controller 0 ... ProductID 654", 0x028e: winebus's PS4 bus reaches it).
v00.76 (Wine commit after 3de53b8): the install-script runner runs (outside the 7: steamservice.exe is a background
program, small image). user.reg: xinput1_1..1_4 and xinput9_1_0 builtin (DirectX's redistributable can put
Microsoft's xinput1_3.dll in system32, which talks to a real Xbox driver and would not see winebus's gamepad).
Settings > Apps' text and the README no longer list install scripts as left out.

## What each process outside the 7 costs (v00.77, 2026-12-01)

The user's idea: Windows' processes inside one PS4 process. For any program it would be a rewrite of Wine's
core (every DLL's data twice, the Unix side's globals per program, 32-bit programs sharing the low 4 GiB, fixed
image bases, one crash closing all), so not that; for Windows' own background programs it is what Windows does
(svchost) and Wine supports (shared service processes, driver groups in one winedevice). Is it worth it? v00.75's
log gave the pool those processes share only in total: 322 MiB with services.exe, two winedevice.exe and
rpcss.exe, ~150 once steamservice.exe ran (and under 256 MiB new programs start among the 7 again,
OUTSIDE_MIN_POOL). The kernel's FMEM table names every one of ours "wineps4.bin".
v00.77 measures, under Settings > Diagnostics > Performance log: each process outside logs "memory outside the
7: <program> after 0/15/60 s: its own mappings, Wine's memory, the pool free" (0 s = after the hand-off, before
Wine: the process's own cost), and its mappings by kind at 15 s (ps4_memory_breakdown); the performance line
lists each one outside with its flexible+shared. Next: if Windows' four cost far more than their mappings or
than one would, merge (all drivers in one winedevice; rpcss and the services in one host); a stuck driver then
holds the others (why winebus left MountMgr's group in v00.72).

## v00.77's run: Worms started, then a kernel trap (2026-12-01)

logs/v00.77 (wine.log only to 110 s: the console was restarted by hand and lost the rest, 4.0 -> 2.4 MB; klog.txt;
screenshot-023050.jpg). v00.76's fix held: Steam ran the install script (vcredist_x86.exe 61-71 s, DXSETUP.exe
72-86 s exit -9, RegVideoDLL.exe + regsvr32) and started Launcher.exe at 99 s; the launcher (Zink, the first
OpenGL program to run) started the game (kernel pid 1076, RADV) at ~118 s and ended. klog then, new in every
saved klog: "Game Close detected", "GnmCompositor Reset Sequence Start", " +++ num clients 1" AFTER the
launcher's dmem_handle_vmspace_exited (Iron Snout's exit in v00.69: num clients 1 BEFORE its vmspace went, no
Game Close); the game's RADV opened the device, 40 submits, ~19 s later "Fatal trap 12: page fault while in
kernel mode" with nothing after it; every WinePS4 process stood (9 FMEM tables unchanged), FTP hung on /data,
the PS4 menu still worked. Likely: the launcher's GPU client outlived its address space (GL context alive at
exit), the PS4 took it for a game closing and reset the compositor under the app's one GPU address space,
which the game was using. Not proven.
"failed to initialize blockpool: Too many open files" is printed at EVERY process start this run (files 98-160
of 257 in wine.log): not the cause.
Screenshot: vcredist_x86.exe (VC++ 2008) "Extraction Failed: Unable to find a volume for file extraction";
unproven: it unpacks to the root of the fixed drive with the most free space (C: or Z: = the console's /).
Measured (v00.77's lines): every process outside the 7 starts at 42.9 MiB of its own mappings (image 16+4,
outside heap 15 at 15 s); after 60 s services.exe 122 MiB, winedevice.exe 99 and 124, rpcss.exe 104,
steamservice.exe 130 ('wine' 50-70 of each). The pool: 655 MiB at services' start, 364 when rpcss started,
283 at 10 s, 72 at 86 s (programs then started among the 7, as designed). Windows' four cost ~400 MiB of it.

## A GPU program's end, and wine.log on the disk (v00.78, 2026-12-01)

- Mesa (wineps4-gl branch, after 26770d8): ac_ps4_quiesce( timeout_ms ) in src/amd/common/ac_ps4_drm.c: the
  submission ring emptied (the submission thread is Mesa's own pthread, not ended with Wine's threads), the
  fence at the last submitted sequence, then sceGnmSubmitDone, all without locks and bounded; klog line
  "radv/ps4: the process ends: GPU idle/NOT idle in N ms (submitted, completed, queued)". The winsys owes a
  sceGnmSubmitDone up to 2 ms after a burst (OrbisWeb v00.38: the PS4 won't suspend an app while one is owed).
- port/ps4_wine_port.c end_gpu(): first in ps4_process_exit_now and ps4_wine_exit (program processes), 1.5 s at
  most; not in wineps4-lite.bin (WINEPS4_LITE: no GPU driver). A program killed from outside (SIGKILL) still
  ends without it.
- port/ps4_main.c: a "log sync" thread fsyncs wine.log every 3 s when lines were written since (v00.77's restart
  by hand kept 2.4 of 4.0 MB).
Check on the next run with Worms: klog's "the process ends: GPU idle" for Launcher.exe, no "Game Close detected"
or "GnmCompositor Reset" as it ends, no Fatal trap.

## v00.78's run: the same trap; the system ends GPU programs (v00.79, 2026-12-01)

logs/v00.78 (klog.txt read while the app stood; wine.log to 441 s: the 3 s fsync kept it). vcredist 100-206 s
(its error box), DXSETUP, Launcher.exe 220.5 s, WormsMayhem.exe 227.1 s, Launcher ended 227.6 s; the game's
sound opened at 243.7 s, then the desktop drew ~nothing from ~245 s (log thread and Steam still ran). klog:
"radv/ps4: the process ends: GPU idle in 0 ms (submitted 3, completed 3, 0 queued), sceGnmSubmitDone made"
then the launcher's vmspace exit, the desktop's sceApplicationLocalProcessKill2 (=> 0x80020003: already gone),
"Game Close detected", "GnmCompositor Reset Sequence Start", the game's RADV device, "Fatal trap 12". So an
owed submitDone or GPU work in flight was not it. Iron Snout's clean end (v00.69): the desktop's kill came
while the process was alive ("Kill process: 0x332 => 0", then num clients 1, then its vmspace exit).
v00.79: a local process that used the GPU (ac_ps4_quiesce found a device) sends "NDME" (with its exit code)
after EXIT and waits up to 5 s (raw nanosleep); the desktop then calls sceSystemServiceKillLocalProcess while
it is alive and skips the second kill when its socket closes (ended_by_system); wine.log says "process N used
the GPU: ended by the system (0x...)". Check: no "Game Close detected" when Launcher.exe ends, no trap.
If the trap comes without "Game Close", the game's own GPU work is the suspect: test WormsMayhem.exe started
without its launcher.

## v00.79's run: the kill while alive changed nothing; the tessellation ring (v00.80, 2026-12-01)

logs/v00.79/klog.txt: Launcher.exe (kernel pid 94) quiesced (GPU idle), the system killed it while alive
("Kill process: 0x5e => 0", as Iron Snout in v00.69), and still, during its vmspace teardown right after map #0:
"Game Close detected", "GnmCompositor Reset Sequence Start"; the game's RADV device; "Fatal trap 12".
The one line every crashing run has and no earlier one: "radv/ps4: tessellation factor ring mapped at
0xff0000000 (256 KiB, the system's fixed address)" - in every GPU process since v00.74 linked the kit's newer
Mesa (4f1149a, for vig8-ps4: the PS4 ignores an app's VGT_TF_MEMORY_BASE). klogs v00.65/69/71: 0 tess lines,
0 Game Close; v00.77/78/79: 2 and 1. A mapping at the system's fixed address makes the process "the game";
its end is then a game closing for the PS4, which resets its compositor, and the next GPU process maps the same
address in the GPU address space the app's processes share.
v00.80 (Mesa wineps4-gl dd35bba): the ring is mapped at the first tessellated work (ac_ps4_tess_factor_ring,
called only when RADV's queue has tessellation rings), not at device creation; klog says "the first
tessellated work: mapping the tessellation factor ring" when it happens. Worms' GL launcher and D3D9 game
never map it. Open: a game that tessellates still maps it, and its end is still a "game close" (harmless
when no GPU process follows it; a game that starts another GPU program and ends would still trap).
v00.79's end-by-the-system stays (it is what Iron Snout's clean end looked like).

## WormsMayhem.exe without its launcher: a blank window, its working directory (v00.81, 2026-12-01)

logs/v00.80b: started from Files, the game ran (no kernel fault, no Game Close: one GPU program) but its window
stayed blank. It is OpenGL (Team17's XSOgl on cg.dll/cgGL.dll), not D3D9. Its own log said "Unable to open
file! (Default.cfg)" and, for each fixed-function shader, "Failed to open file CG/FixedFunction.cg for read
after 10 attempts" (10 s each); its XOM0-PS4-*.log never reached the game folder. Files starts a program with
its Unix path and Wine took the working directory from the app's Unix one, which is on no drive: C:\windows.
The launcher starts it in its folder, so that run found its files.
v00.81: program_main (port/ps4_main.c) changes to the folder of the last argument that is an existing file's
Unix path before Wine starts, as Explorer does; a program a Windows program starts gets its parent's choice
from Wine. Next: the game from Files with its files found, which also says whether the trap is the handover
(launcher -> game) or the game's own drawing.

## v00.81's run: GTA's videos, and the GPU handover (v00.82, 2026-12-02)

logs/v00.81 (klog.txt read while the PS4 stood; wine.log's first 256 KiB). gta-sa.exe ended with exit code 1 at
33.6 s: "Unimplemented function winegstreamer.dll.winegstreamer_create_wm_sync_reader" (wmvcore's delay
import; winegstreamer is not built, the PS4 has no GStreamer). Wine b913a5b: wmvcore's readers
(WMCreateSyncReader, WMCreateSyncReaderPriv, WMCreateReader) look winegstreamer.dll up and return
HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND) without it, as Windows without the codec; the game may skip its
videos. Worms via its launcher: the kernel's view of three GPU programs in a row: gta-sa.exe (the first after
the app's start, 298 submissions, fine) ended -> "Game Close detected", compositor reset; Launcher.exe opened
the GPU minutes later and ran (3 submissions); it ended -> Game Close; WormsMayhem.exe opened the GPU 1.5 s
later and the kernel faulted after its 40th submission (v00.78's wine.log: launcher end 227.5 s, game's GPU
229.2 s, submit 40 at 239.6 s, its last line 244.2 s: ~17 s after the reset began). Every GPU program's end is
a Game Close for the PS4 since v00.77 (cause unknown); a GPU program that opens the GPU during the ~20 s after
it faults the kernel, one that comes later runs.
v00.82: the handover wait. end_gpu records CLOCK_MONOTONIC in /data/WinePS4/gpu-ended when a GPU program
ends; Mesa's device creation calls the weak hook ac_ps4_before_gpu_open (Mesa wineps4-gl bd34a1d) before it
loads the GPU driver, and WinePS4's (port/ps4_wine_port.c) waits until 30 s have passed since
(WINEPS4_GPU_WAIT seconds; Settings > Diagnostics > GPU handover wait, off: 0). wine.log says "a GPU program
ended N s ago: waits M s before opening the GPU" and "opens the GPU".

## GTA San Andreas runs; its sound, the mouse, closing programs (v00.83, 2026-12-02)

v00.82 on .90: GTA SA plays (its videos skipped). logs/v00.82: stream 2 of gta-sa.exe ran dry up to 43 times a
second while the game used ~40% of the app's 7 cores: its sound threads were late, not the CPU short. Wine's
wineserver applies SetThreadPriority with Linux and macOS calls only: on the PS4 DirectSound's mixer thread,
mmdevapi's timer thread and winmm's (all THREAD_PRIORITY_TIME_CRITICAL) ran with the game's busy ones.
Wine b8f76f1 (ntdll unix, __PS4_WINE__): ps4_windows_priority after ThreadPriority/ThreadBasePriority and at a
thread's start: the thread's base priority moves it from ps4_new_thread_priority (700 programs, 760 web
helpers) by 10 a step, 40 for time critical/idle, never above 650 (desktop 640, wineserver 600 stay ahead);
scePthreadSetprio on the thread's pthread_id (its TEB's ntdll_thread_data, same process only).
The mouse (shell/input.cpp): sceMouseRead 64 reports at a time until fewer come (8 a frame lost a fast mouse's
movement); its buttons stay held between reports (they were let go in a frame without a report: the right button
held to aim in GTA was released while the mouse stood still), a press and release in one frame still a click.
The pointer: Windows' speed slider's multipliers (10: 1 count = 1 pixel; was 1.6) and an "Enhance pointer
precision" curve (0.6x slow, up to 2.8x quick, by counts per 8 ms). Games that take the mouse (clipped or
hidden cursor) get its counts as they came (Input::mouse_raw_dx/dy), as a PC's raw input.
Closing: Alt+F4 with a program in front sends its active window SC_CLOSE (also a full-screen game that keeps
its keys); OPTIONS + the touch pad's button held a second does the same, and again within 10 s ends the
process (ps4_local_kill, as Task Manager's End task). Alt+Tab was there (v00.6x).

## v00.83's run: the sound still ran dry, the mouse in GTA (v00.84, 2026-12-02)

logs/v00.83: the sound still ran dry (up to 37 a second) with gta-sa.exe at 19% of the cores: the priorities were
not it (kept: they are right). Cause: DirectSound keeps 3 times its stream's latency written ahead
(dsound/primary.c: aclen = min(buffer, 3 * frag), frag = GetStreamLatency); wineps4.drv said period + 0.67 ms =
10.7 ms, so 32 ms were queued, and any 30 ms hold-up of its mixer thread (its event wait goes through the
wineserver) emptied the port. Wine d80f161: a stream's latency is max(period, 30 ms) + 0.67 ms (DirectSound
keeps ~90 ms ahead), the desktop's ring keeps 100 ms (RING_AHEAD_MS).
GTA reads the mouse through DirectInput 8 (raw input, flags 0x230); the server's raw delta is taken before the
cursor is clipped, so a relative move reaches it whole. The user: aiming "moves one direction or so". The mouse
now as KBM-PS4 reads it (shell/usbmouse.cpp, KBM-PS4/kbm/source/main.c's reader): libSceUsbd loaded by path,
every non-Sony boot mouse interface detached from the system's driver, claimed, its report descriptor parsed (X/Y
16 bits for most mice), read in a thread (priority 600) every report; boot protocol when the descriptor isn't
understood; looked for again every 2 s; given back at Power > Exit. libSceMouse still reads a mouse the system
keeps (claim refused). Settings > Diagnostics: "USB mouse read directly" (WINEPS4_USB_MOUSE=0 off), "Mouse log"
(WINEPS4_MOUSE_LOG=1: each second's counts, source, the largest in a frame, buttons).

## v00.84's run: libSceMouse, frames, sound (v00.85, 2026-12-02)

logs/v00.84 (and the user's clip gta-clip-20261202_202800.mp4 from /user/av_contents/video/NPXS20001/WINE00002/2ec).
- libSceUsbd: sceKernelLoadStartModule("/system/common/lib/libSceUsbd.sprx") from the app = 0x80020002: the app
  can't load it by path (a payload could). libSceMouse read instead (research/mouse/libSceMouse.sprx, decrypted
  by the FTP; dis.txt): it opens /dev/hid (libSceMbus), reads kernel records of 0x18 bytes with ioctl 0x80104801
  (+0 time, +8 X int16, +0xa Y int16, +0xc buttons, +0xe wheel int8, +0xf tilt, +0x10 left-handed, +0x14 the
  user's pointer speed 0-8), merges devices (16-bit adds), and unless the speed is 4 scales X/Y: thresholds
  {1,3,7,15,-,1,0,1,0}: speed 0-3 halves a move above it, 5-6 doubles, 7-8 makes it 4 times. v00.85
  (shell/usbmouse.cpp mouse_unscale_patch): in this process's copy, "cmp esi,4; jne" (83 fe 04 75 0e 44 89 43 f4 41
  0f bf 79 0a, once, +0x1537 of its text) has its jne made NOPs (sceKernelMprotect 7, then back): the counts at
  every speed. wine.log says "libSceMouse gives the mouse's counts at every pointer speed (patched at +0x...)"
  or why not.
- Frames: GTA at 1920x1080 (8 MiB a frame) through the display socket inside the present; the program waited
  until the desktop read it and swizzled it under the windows' lock. ~15 frames a second on the desktop, gta-sa.exe
  20-25% of the cores. v00.85 (Wine 933eb90): queue_frame (wineps4.drv vulkan.c) copies the frame once and a
  sender thread (no Wine thread: ps4drv_send_frame_packed, no ERR) writes the newest, a frame the desktop had no
  time for is replaced; Settings > Diagnostics "Frames sent apart" (WINEPS4_FRAMES_ASYNC=0: as before). The
  desktop (shell/winwindows.cpp to_canvas) swizzles BGRX/alpha 4 pixels an SSSE3 instruction before the lock and
  memcpys rows under it.
- Sound still ran dry 16 times a second with 80 ms queued: Audio log (on by default) now says, when a stream has
  less than two periods left for the desktop, how long ago the program last wrote and what it gave that isn't in
  the ring yet (report_late).

## The thread profile (v00.86, 2026-12-03)

Why is GTA SA slow (v00.85: gta-sa.exe 19% of the app's 7 cores; DirectSound's mixer wrote every 27-55 ms while
WinePS4's timer signals it every 10 ms)? ps4-kit's hot profiler (ps4_sampler.cpp) can't be used in a program
process: it looks at threads with SIGUSR1, which Wine's ntdll uses to suspend threads. Instead the desktop reads
the kernel's record of every thread (kern.proc.all, as the freeze report: port/ps4_kstate.c, calibrated by the
kernel report thread) every 100 ms: Settings > Diagnostics > Thread profile (WINEPS4_THREAD_PROFILE=1, off by
default). Every 10 s per process (the desktop, each program): its 8 busiest threads with CPU % of a core
(ki_runtime), running / ready with no core / on a kernel lock / asleep, and the sleeps' messages (select, sbwait:
sockets, wineserver's; umtxn: locks and conditions; nanslp: sleeps). The kit's other new pieces: its D3D9 layer
(uncommitted, another session's) draws only screen-space quads, no use for GTA; its RADV patches 0032/0033 are
already in wineps4-gl.

## v00.86: GTA SA "exit code 1" - an empty system.reg (v00.87, 2026-12-03)

logs/v00.86: wineboot, explorer and gta-sa.exe all ended with exit code 1 in 0.1 s: "system.reg is not a valid
registry file", "user.reg: Mismatched architecture '#arch=win64'", "'/data/WinePS4/prefix' is a 32-bit installation,
it cannot support 64-bit applications". The console's prefix/system.reg had 0 bytes (2 Dec, after a freeze and a
restart by hand): wineserver's save_branch writes reg<pid><n>.tmp and renames it over the file, and the PS4 kept
the rename but not the data. v00.87: Wine 646a8f6 (server/registry.c, __PS4_WINE__): fflush + fsync before the
rename. port/ps4_main.c check_registry (after setup_prefix, before wineserver): system.reg, user.reg, userdef.reg
must start "WINE REGISTRY Version 2"; a whole one is copied to <name>.last-good, a broken one is put back from
its .last-good, else from the package's prefix (registry-only installs such as Steam's then need installing
again); wine.log says which.

## Diagnostics in three columns (v00.88, 2026-12-03)

The user's screenshot (logs/v00.87/screenshot-222753.jpg): Settings > Diagnostics showed 18 of 20 switches in two
columns of 100 px; Thread profile and Starvation guard were below the window. v00.88: three columns (7 rows), the
details at 17 px lines; the USB mouse switch's text shortened to fit three lines.

## The handover again: GTA started twice froze the PS4; the desktop's sceGnmSubmitDone (v00.89, 2026-12-03)

logs/v00.88 (klog.txt, wine.log, gpu-hang.txt from /data/Crema/gpu: the kit's Mesa writes its hang report and
radv-ps4.log there, hard-coded). gta-sa.exe ran (1686 submissions) and ended at 33.5 s: Game Close, compositor
reset. The second gta-sa.exe opened the GPU at 90 s (56 s later: the 30 s handover wait didn't hold it) and ran,
then the GPU hung: "GPU failed to become idle within 500 ms after submitDone", RADV "waiting for 198, completed
197", the hang dump: CP/CPG/WD/IA/SPI busy on a 3-vertex DRAW_INDEX_AUTO (a full-screen pass) of submission 198;
the system killed SceShellUI for the HP3D timeout: the PS4 froze. Every failure so far comes after a GPU program's
end (Game Close), never in the first GPU program after the app starts, at 2 s (Worms: kernel fault) or 56 s (GTA:
GPU hang): the wait is not it. OpenNOW-PS4's finding (ps4/README.md): once anything used the GPU, the system goes
on with a step (suspend) only at the app's next sceGnmSubmitDone. The desktop owns VideoOut and never called it,
so the compositor's reset waited for the next GPU program's SubmitDone and ran under its work. v00.89: the desktop
loads libSceGnmDriver (/<sandbox word>/common/lib) and calls sceGnmSubmitDone at most every 4 ms, after each flip
and each pass of its loop (shell/screen.cpp screen_gpu_done; WINEPS4_DESKTOP_SUBMITDONE=0: off). The handover
wait stays. The chicken switches (set_chicken_switches(2) with direct memory aliasing) don't follow Game Close
(v00.71: 27 of them, no Game Close).

## v00.89 crashed at start: the desktop may not call sceGnmSubmitDone (v00.90, 2026-12-03)

(v01.65: misread. The first fault was a signal 11 on that thread, in crash.log; the SIGSYS is the PS4's answer to the kit's _exit after
it: rdi 0x8b is 139 = 128 + 11, the exit code. That sceGnmSubmitDone may not be called there was never shown.)

logs/v00.89 (klog.txt): the app's crash dump: SIGSYS on the desktop thread in libkernel (rax 0, rdi 0x8b),
backtrace shell::screen_gpu_done -> ps4_shell_run -> main, after ~10 s of calls (the desktop loaded
libSceGnmDriver but never opened the GPU: OpenNOW's processes call it only after RADV's device). v00.90:
screen_gpu_done off unless WINEPS4_DESKTOP_SUBMITDONE=1. Instead the next GPU program clears the held reset:
Mesa wineps4-gl d7a05d4 calls the weak ac_ps4_after_gpu_open(submit_done) right after ps4_load_gnm, before the
device does anything; WinePS4's (port/ps4_wine_port.c), when a GPU program has ended in this session
(/data/WinePS4/gpu-ended exists: the desktop unlinks it as the app starts, in check_registry), calls
sceGnmSubmitDone, waits 2 s, calls it again, and logs "a GPU program ended before it: sceGnmSubmitDone before
its first work". The handover wait is 5 s now (WINEPS4_GPU_WAIT; its switch turns both off). Thread profile
works (v00.89's wine.log: piperd/sbwait waits of the background programs).

## GTA San Andreas' GPU hang at submission 198: radv's dummy pixel shader input (v00.91, 2026-12-03)

v00.88's "second start" hang wasn't the handover: v00.90 hung GTA's FIRST start in the same place (logs/v00.90/run2:
gpu-hang.txt, klog.txt), waiting for submission 198, 2 s after DXVK's first present (the loading screen), the same
draw both times (CP's last wait 0x43f463d008, IB 0x43f2970000 remain 0x98). The PS4's dump: SPI, IA, WD, CP busy,
every shader stage idle (no wave launched). The last draw's pixel shader reads only gl_FragCoord as integers:
SPI_PS_INPUT_ENA/ADDR 0x8080 = POS_FIXED_PT + LINE_STIPPLE_TEX, the dummy radv_compute_spi_ps_input adds when no
PERSP_*/LINEAR_* input is on (Mesa 26: "tested on Navi10, Navi21, Navi31"; earlier Mesa used PERSP_CENTER). GCN
needs a barycentric pair on: GFX7 hangs on LINE_STIPPLE_TEX alone. It hit only some starts (v00.84-v00.87 and
v00.88's first start passed): likely whether DXVK had that pipeline ready for that frame. Mesa wineps4-gl 2ed4400:
gfx_level < GFX10 gets PERSP_CENTER (the argument layout follows spi_ps_input_ena, radv_shader_args.c). The kit's
Mesa (~/ps4kit-build/src/mesa, ps4-kit) has the same code: every port's RADV can hit it.

## Correction: the hang is DRAW_INDIRECT_MULTI, not the dummy pixel shader input (v00.92, 2026-12-03)

v00.91 hung the same way (logs/v00.91), its shader already PERSP_CENTER (SPI_PS_INPUT_ENA 0x8002): that draw was
the wrong one. The execution check's WRITE_DATA right after the draw at 0x...920 was NOT done, so the CP stopped at
that draw: a DRAW_INDIRECT_MULTI (DRAW_COUNT 2, no count buffer, draw id on, records at 0x43fbe70200, stride 16),
which radv emits whenever drawCount > 1 (DXVK merges consecutive indirect draws: why only some starts hit it). The
later draw only had its registers set (the CP's fetcher reads ahead): read the stuck draw from the execution check,
not from the PS4 dump's shader addresses. The PS5's CP runs DRAW_INDIRECT_MULTI (PS5_Vulkan HARDWARE_FINDINGS); the
PS4's 2013 GFX7 firmware appears not to. Mesa wineps4-gl df3d025 reverts 2ed4400, 14c68f7: on __PS4__, an indirect
draw without a count buffer becomes one DRAW_INDIRECT per record (offset i * stride, the draw id register set to i
first). With a count buffer (vkCmdDrawIndirectCount) it is still DRAW_INDIRECT_MULTI. ps4-kit: patch 0035 taken back
(unpushed); the new change waits in ~/ps4kit-build/src/mesa's stash until the console confirms it.

## GTA San Andreas' frame rate: DirectSound's resampler took a core (v00.95, 2026-12-05)

v00.94's Code profile (logs/v00.94): the thread at 99% of a core was DSOUND.dll's mixer, 90% of its samples in
one page of DSOUND_MixToPrimary (+0xf000; +0xa000, the format converters, 3%). The game's own thread (low
addresses, gta-sa.exe) ran 14-19% and slept ~84% on piperd (wineserver: waiting for a lock the mixer held),
2-8 flips/s. Wine's cp_fields_resample interpolates ~66 FIR taps anew for every output sample and runs them per
channel, for every buffer not at the device's rate (GTA's engines change rate all the time), on 32-bit x87 code.
Wine 365ae5a: dsound resamples linearly (cp_fields_resample_linear: the same positions and advance) unless
WINEPS4_SOUND_FIR=1 (Settings > Diagnostics > Full-quality sound resampling). The profiler's 32-bit flag
compared mc_cs with Linux's 0x23; the PS4's 64-bit user selector is 0x43 (the +seh traces' cs=0043): now
anything else counts as 32-bit.

## FSGSBASE: the PS4's CPU lacks it; Steam's web helper stack overflow (v00.97, 2026-12-05)

v00.96's probe (logs/v00.96): CPUID 7 EBX 0x8 (BMI1 only, no FSGSBASE), rdfsbase faults: every call from 32-bit
code into Wine's Unix side keeps its two sysarch(AMD64_SET_FSBASE) calls; no cheaper way on this CPU.
Steam didn't open: steamwebhelper.exe ended every 10 s with STATUS_STACK_OVERFLOW in a libcef recursion
(+0x158ec29 .. +0x1a059cd repeating) that called windows.ui's UISettings2::get_TextScaleFactor ~5600 times; Wine
returned E_NOTIMPL. Wine cf503ab: TextScaleFactor 1.0, TextScaleFactorChanged accepted (never raised).

## v00.97's Steam fix never ran: the console's prefix kept November's DLLs (v00.98, 2026-12-05)

v00.97 RAN on .90 (logs/v00.97 and Steam's logs in steam/; user: "steam exit 0"): the second steam.exe ended with
exit 0 (it handed over to the first, still running); the web helper still logged windows.ui's old
"uisettings2_get_TextScaleFactor ... stub!" and overflowed its stack, then hung (no window). The package's
lib/wine/x86_64-windows/windows.ui.dll was the new one (same md5 as the build), but Wine on the PS4 ran
system32's copy, and that copy came from the PC prefix made on 2026-10-31: package.sh deduped only files equal
to lib's, so dsound, kernelbase, msctf, windows.ui and wmvcore (64- and 32-bit) shipped as their October builds,
and the console copied its prefix only once anyway (PREFIX_VERSION). So Wine DLL fixes since then (Wine commits
in those five DLLs) may never have run on the console.
v00.98: system32-from-lib.txt lists every Wine builtin copy with its lib file's md5 (Wine's own copies by the
"Wine builtin DLL" mark, even when older); at each start the console copies the lines whose checksum it hasn't
copied yet (PREFIX_DIR/.wineps4-system32), skipping files there that aren't Wine's own (a program's native DLL).
The first start of v00.98 copies all 1419 once.

## v00.98's run: Steam's loop is Chromium's system font, DirectWrite had no TrueType fonts (v00.99, 2026-12-05)

v00.98 RAN (logs/v00.98): "Windows' DLLs: 1409 copied", the new windows.ui ran (no stub line), and the web helper
still overflowed its stack every ~11 s in the same libcef cycle. Read from Steam's libcef.dll (Chrome 126): the
cycle's top is gfx::win SystemFonts' lazy setup (+0x158ea80: SPI_GETNONCLIENTMETRICS, GetDC, GetDeviceCaps
LOGPIXELSY, then a font per kind) and the font from an HFONT (+0x158edc0: CreateFontIndirectW, SelectObject,
GetObjectW, GetTextMetricsW) whose Skia typeface lookup by name ("Tahoma") fails and falls back to the default
font, which asks the unfinished setup again. Wine's DirectWrite builds its system fonts only from HKLM\...\Windows
NT\CurrentVersion\Fonts, and the console's has just coure/sserife/serife/smalle .fon (v00.87 put back the
package's system.reg; the console prefix has no windows\Fonts folder): no TrueType font at all. v00.99 (Wine
42041a6): dwrite also lists WINEDATADIR\fonts\*.ttf/ttc/otf (Tahoma, Liberation, ...).

## v00.99's run: Steam opens; its service, GTA IV, and what the 7 cost (v01.00, 2026-12-05)

v00.99 RAN (logs/v00.99, Task Manager screenshot): Steam opened and Iron Snout played from it.
- Steam's service: services.exe started SteamService.exe /RunAsService outside the 7 (process 81), Wine's service
  manager waited its 10 s (ServicesPipeTimeout) and gave up ("service Steam Client Service failed to start"),
  ending it; Steam then had no service pipe (service_log: BOpenService 1060, pipe GLE 2). v01.00: system.reg gets
  ServicesPipeTimeout "60000" at each start if missing (add_system_defaults).
- GTA IV (C:\GTA IV\GTAIV.exe): its 1911.dll (imports d3d12 ordinal 101, CreateDXGIFactory2, DCompositionCreateDevice,
  waveOut) made a D3D12 device: Wine's d3d12 (vkd3d) asked DXVK's adapter for IWineDXGIAdapter (f0db4c7f...,
  "Unknown interface query"), no device, then a read of 0x2c in 1911.dll+0x3d308 (an object never made). v01.00:
  AppDefaults\GTAIV.exe dxgi=builtin (Wine's DXGI; the game's d3d9 stays DXVK's). Wine's DXGI adapter on the PS4
  is wined3d's (GL fails, no3d); d3d12 then finds no matching Vulkan device by UUID/PCI ids and vkd3d picks the
  first itself. Untested.
- The 7: never full in this run (desktop, explorer, Steam, its web helper, Iron Snout). The tighter wall is the pool
  outside the 7 (~310 MiB with Windows' four, 147 MiB with SteamService): each process outside costs 100-134 MiB, of
  which "Wine's memory" 53-84 MiB (its private copies of Wine's DLLs and heaps).

## v01.00's run: GTA IV needs DirectComposition; one driver host; x87 hang (v01.01, 2026-12-05)
- With Wine's dxgi (v01.00) GTA IV gets its D3D12 device, command queue and Vulkan device, then 1911.dll
  (its D3D12 renderer) calls `DCompositionCreateDevice(NULL, IID_IDCompositionDevice)`: Wine's dcomp was a
  stub (E_NOTIMPL), the renderer's setup gave up, and a later call used its null object (read of 0x2c at
  1911.dll+0x3d308, from +0x3945f). Its setup (1911.dll+0x39dfe..0x3a0b5): factory
  CreateSwapChainForComposition (also a stub), device CreateTargetForHwnd(its window, topmost), CreateVisual,
  visual SetContent(swapchain), target SetRoot(visual), device Commit.
- Wine (dlls/dcomp): a minimal IDCompositionDevice/Target/Visual that keeps the content and says yes;
  dxgi: a composition swapchain is made with CreateSwapChainForHwnd on the program's active window (else its
  largest visible top-level window), alpha mode unspecified, stretch scaling. Logs
  "dxgi: a composition swapchain (WxH) presents to the program's window".
- After the crash GTA IV's thread hung, not ended: the PS4 libc lock's fwait raised the x87 exception GTA IV
  left pending (SIGFPE in the Unix side -> ARRAY_BOUNDS_EXCEEDED, undispatchable). ntdll's fpe_handler now
  clears the pending x87 state when the fault is inside the Unix side. The hung GTA IV kept the GPU, so the
  two GTA SA starts after it found no EGL config and no Vulkan device (exit 3): not a GTA SA fault.
- One driver host: winebus's Group is set to "System Bus Extender" (MountMgr's), so both drivers share one
  winedevice.exe outside the 7 (about 100-125 MiB of the ~300 MiB pool back). `WINEPS4_ONE_DRIVER_HOST=0`
  in env.txt puts winebus back in its own process.
- Pool outside the 7 at v01.00: rpcss 99, services 111, winedevice 100 and 125 MiB = 302 MiB used.

## Shared code test: can processes share one copy of Wine's DLLs? (v01.02, 2026-12-05)
- Outside the 7 each process costs the pool 100-134 MiB, half of it Wine's DLL images, which each process
  reads into private memory (16 KiB host pages, and port/ps4_wine_vm.c refuses file maps that run code).
  Direct memory doesn't map across processes (v00.69, 0x8002000d), so the candidates are file mappings
  (/app0, /data) and named shared memory.
- Settings > Diagnostics > Shared code test (WINEPS4_CODESHARE_PROBE=1, off by default): the desktop writes
  /data/WinePS4/codeprobe.bin and makes named shm /wineps4-codeprobe (8 MiB, `mov eax,42; ret` on each
  16 KiB page; the pkg has /app0/wine/codeprobe.bin). Each program's process, before Wine starts, maps each
  shared read-only, shared read+exec (else read then mprotect) and private read+exec, reads all 8 MiB,
  calls the code, and logs what it took from its free flexible memory (outside the 7: the pool).
  Lines: "wineps4: shared code test: <program> (outside the 7 | one of the 7): ...".
- If a source maps with exec, runs, and costs an outside process ~0 KiB: build Wine's PE DLLs with 16 KiB
  section/file alignment and map their images from it.

## v01.02's run: GTA IV plays at 8-10 fps; the 32-bit FS switch; first shared code results (v01.03, 2026-12-05)
- GTA IV now runs: 1911.dll's D3D12 try finds no window yet ("composition swapchain ... no window") and the
  game goes on with Direct3D 9 on DXVK 3.1.1, fullscreen 1920x1080. The clip (clips/20261205_045713_*.mp4)
  shows DXVK's counter at 8-10 fps driving, 18.8 in the menu. GTA SA ran after it (v01.01's x87 fix).
- Profile while driving: thread 102180 (DXVK's submit thread) 92% of a core, 72% of its samples in
  `__wine_unix_call_dispatcher`: a 32-bit program's every Unix call sets the FS base by sysarch on the way in
  and again on the way out (wrfsbase is off), and each D3D9 draw is several Vulkan calls through winevulkan.
  The game's main thread sleeps 69% waiting on it. Other game threads were "ready with no core" up to 38-44%
  while the app used about half of its 7 cores.
- Shared code test (programs only: the switch was turned on after the start, so the desktop made neither
  the /data file nor the named shm; v01.03 makes them at the next program's start): /app0's file maps
  shared and private, its contents right, but its code FAULTS when run, and reading 8 MiB of it took 8 MiB
  of the process's own memory. A file mapping saves nothing on the PS4. Named shm still to see.
- v01.03: each process logs its core masks ("wineps4: cores:"); Settings > Diagnostics > 32-bit call test
  (WINEPS4_CALL_PROBE=1): the cost of one sysarch FS switch, and whether I386_SET_LDT gives a selector that
  reads the right memory and stays right across sleeps. If it does, the dispatchers can load the 32-bit
  side's selector instead of a second system call (Linux's way).

## v01.03's run: no shared code on the PS4; one FS switch costs 1.19 us; LDT retried (v01.04, 2026-12-05)
- Shared code test, all sources (/app0 file, /data file, named shm), all processes: maps fine, contents right,
  but code run from any of them FAULTS (shared or private, exec at mmap or by mprotect). Code pages must stay
  in each process's own memory (direct or flexible, as now): sharing Wine's DLL code is not possible.
- What reading 8 MiB costs a process among the 7: /app0 file 7-8 MiB, named shm 8 MiB, /data file 0 KiB (the
  file's pages aren't counted to the process). So read-only, non-code parts of DLL images (.rdata, resources)
  could be mapped from /data copies at no cost to the 7, if 16 KiB aligned. Outside the 7 every figure read
  0 KiB: sceKernelAvailableFlexibleMemorySize there doesn't see these mappings, so unknown for the pool.
- 32-bit call test (GTAIV.exe): one sysarch AMD64_SET_FSBASE = 1.19 us, two per Unix call round trip.
  I386_SET_LDT: EINVAL, but the arguments were padded (FreeBSD's i386_ldt_args packs its pointer): v01.04
  packs them and also tries slot 1.
- Core masks: cpuset_getaffinity said ERANGE with 32 bytes: v01.04 tries 8, 16, 4, 32.
- Settings > Diagnostics scrolls by rows (D-pad, right stick, wheel) with a scroll bar: 27 switches.

## v01.04's run: no LDT on the PS4; all 7 cores; Diagnostics re-laid (v01.05, 2026-12-05)
- I386_SET_LDT with packed arguments: EINVAL for an auto slot and for slot 1, in every process. The PS4's
  kernel has no user LDT: no selector-based FS for the 32-bit side. One sysarch FS switch: 1.16-1.66 us.
  Every 32-bit Unix call stays at two. What's left: fewer crossings (winevulkan batching DXVK's vkCmd*
  calls in the 32-bit PE side and sending them in one Unix call), a big change.
- Core masks: 0x7f for every thread and process (all 7 cores): "ready with no core" isn't affinity.
- GTA IV again: DXVK's thread 66% of its samples in the dispatcher's page; the main thread 74% in two pages
  of GTAIV.exe (+0x1d000-0x1e000: likely its wait for the render thread).
- Diagnostics (v01.05): two columns, each row as tall as its longer description (Canvas::wrapped_lines),
  14 px between rows, window 1320 wide; scrolling by rows as v01.04; clicks hit the cards as drawn.

## Vulkan call batching for 32-bit programs (v01.06, 2026-12-05)
- Why: a 32-bit program's every Unix call costs two sysarch FS switches (1.2-1.7 us each; no wrfsbase, no
  user LDT). GTA IV's DXVK submit thread spent two thirds of its time crossing.
- Wine (dlls/winevulkan, commit "winevulkan: PS4: batch ..."): in the i386 PE side UNIX_CALL goes to
  wine_vk_call (loader.c). Calls whose thunk32 is a plain `static void` that converts nothing (171 vkCmd*:
  Draw*, Bind*, PushConstants, SetViewport/Scissor, dynamic states, Blit/Copy/ClearAttachments, ...) are
  recorded in a 256 KiB buffer of the thread's with copies of their arrays (lengths from vk.xml), plus
  vkUpdateDescriptorSetWithTemplate and vkCmdPushDescriptorSetWithTemplate(KHR) with the template's data size
  (recorded at vkCreateDescriptorUpdateTemplate). Any other call of the thread first sends the buffer in one
  Unix call, unix_wine_vk_batch -> vulkan.c's wow64_wine_vk_batch, which runs each record's thunk32 in order.
  Not batched (they convert): BeginRendering, PipelineBarrier(2), PushDescriptorSetKHR, CopyBuffer, ...
- loader_batch.h is generated: scripts/gen-vk-batch.py <dlls/winevulkan> <mesa's vk.xml>. Regenerating Wine's
  thunks with make_vulkan drops the enum entry and table rows (vulkan_thunks.c, loader_thunks.h): redo them.
- Settings > Diagnostics: "Vulkan call batching" (WINEPS4_VK_BATCH=0 off), "Vulkan batch log"
  (WINEPS4_VK_BATCH_LOG=1: per 10 s, calls batched, batches, the calls that sent them).

## v01.06's run: batching works; DXVK's per-draw calls here are the "2" forms (v01.07, 2026-12-05)
- No broken batch, no crash. Driving (10 s): ~830k calls batched in 235k batches, 487k still crossing by
  themselves. What sent the batches: vkCmdSetDescriptorBufferOffsets2EXT 199k, vkCmdPushConstants2KHR 28k,
  vkCmdPipelineBarrier2 4k, vkCmdSetDepthBias2EXT 4k. DXVK 3.1.1 on RADV Bonaire uses descriptor buffers and
  the maintenance6 "2" calls, which take an info struct that Wine's thunk converts (not plain).
- DXVK's submit thread: 92% of a core before -> 35% (still 87% of its samples in the syscall dispatcher page).
- v01.07 batches vkCmdSetDescriptorBufferOffsets2EXT, vkCmdPushConstants2(KHR) and vkCmdSetDepthBias2EXT by
  hand (loader.c) when their info has no pNext: a copy of the info and its arrays; the thunk converts the
  copy when the batch runs. The log's top list fixed (it repeated calls with negative counts).

## v01.08: what limits GTA IV now (2026-12-05)

v01.07 (logs/v01.07; user: 10-14 fps, 7-8 with many cars and buildings): batching works, 870k calls a
10 s in 6.4k batches, 21k crossing alone (barriers, depth bias with pNext, BeginRendering). DXVK's
thread is no longer the limit. Now wineserver's thread is: 90% of a core, while GTA IV's worker threads
(102835, 102836) spend ~80% of their samples in the syscall dispatcher and kernel (64:800003000,
64:6002e000) and sleep on piperd (waiting for wineserver's reply); 32-bit code only 11% of their time.
More AI on screen = more of these waits. Suspect: Windows events/semaphores of GTA's job threads going
through wineserver (select / event_op). v01.08 adds Settings > Diagnostics > Server request profile
(WINEPS4_SERVER_PROFILE=1, Wine server/request.c): every 10 s the requests, the share of a core, the
top 12 by time, how many selects waited, and requests by process. If select/event ops lead, the fix is
fast waits in shared memory (_umtx_op), as Proton's fsync/ntsync.

## v01.09: fast waits (2026-12-05)

v01.08 (logs/v01.08b, Server request profile on, GTA IV driving, 8-9.5 flips/s): wineserver handled
~17,500 requests a second, all synchronization: select 51% of its time (90k a 10 s, a third had to
wait), release_mutex 26% (60k), event_op 11%, release_semaphore 6%; 95% from GTAIV.exe. Handling them
took 15% of a core, but the thread ran 93%: the rest is the pipes, poll and replies around each one.
GTA's main thread slept 68% on piperd (waiting for wineserver's answers), its two job threads ran 10%
game code and 80% system calls.

Fix: Wine 11's in-process synchronization (made for Linux's ntsync driver) on a driver of our own in
shared memory, port/ps4_ntsync.c (+ port/include/linux/ntsync.h, HAVE_LINUX_NTSYNC_H in the port's
config.h). wineserver makes the table (ps4_anon_shm, 1.7 MiB: 32767 objects, 2048 waits at once) and
sends its descriptor to every process as /dev/ntsync's would go; objects are numbers (base 0x40000000,
13-bit generation, 15-bit slot), not descriptors: get_inproc_sync_fd's reply carries the number in
`type` (type in the low 3 bits), get_inproc_alert_fd's in `handle`. One lock for the table (signals
blocked while held, a dead holder freed after 2 s); waiters sleep on their own word with _umtx_op
(shared WAIT_UINT/WAKE), 200 ms slices so a lost wake-up only costs time; the changer takes for
waiters in arrival order, as the driver does. Thread death frees its wait blocks (abandon_inproc_mutexes).
Settings > Fast waits (WINEPS4_FAST_SYNC=0: off). The request profile adds a "fast waits:" line
(calls, waits, slept, woken by another, woke by their own slice: >0 means cross-process wakes fail).

## v01.10: frames in shared memory (2026-12-05)

v01.09 (logs/v01.09; user: "great performance"): GTA IV 39-43 flips/s (was 8-9). wineserver 369-1100
requests/s, 1-3% of a core; fast waits 460k calls a 10 s, 230k waits (50k slept, 45k woken by another,
<15 by their own 200 ms slice: cross-process umtx wakes work). Now the CPU is full: GTA 61% of the 7
cores, its threads "ready with no core" 22-73%; the desktop's display client 64% of a core and its
drawing 35%, GTA's frame sender 30%: each 8 MiB frame was copied five times on the CPU (queue, socket in
and out, to_canvas, into the window). v01.10: wineps4.drv/vulkan.c shm_frame copies the frame once, in
the canvas's order (SSSE3), into one of two slots of named shared memory (/wineps4-frames-<pid>-<n>,
port ps4_named_shm), sends PS4_DISPLAY_FRAME_SHM (header only); shell/winwindows.cpp maps it (and
unlinks the name), copies the slot into the window and sets done[slot]. Both slots unread: the frame
is dropped. Settings > Frames in shared memory (WINEPS4_FRAMES_SHM=0: the socket).

v01.10 (logs/v01.10): 41.5-42.4 flips/s steady, but the frames still went through the socket: the
driver is built from the Wine tree's dlls/wineps4.drv, not wine-overlay/ (the overlay is copied in by
scripts/apply-display-edits.py at setup only), and that directory has its own ps4_display.h. v01.11:
vulkan.c and ps4_display.h copied into the Wine tree (committed there); the overlay keeps the same.
Edit the Wine tree's wineps4.drv, then copy back to wine-overlay/.

v01.11 (logs/v01.11): WORKS. "process 259's frames in shared memory (16260 KiB)"; GTA IV 48-52 flips/s
(was ~42); the display client 67% -> 15% of a core, the desktop and wineserver 23% -> 9% of the 7 cores.
Left: the desktop's drawing 31% (10.5 ms a frame: window -> scene -> screen, two more copies).

## v01.12: full-screen games shown directly (2026-12-05)

After v01.11 a full-screen game's frame still went slot -> window pixels (display client) -> scene
(winwin_patch) -> screen (present): three 8 MiB copies, the desktop's drawing 31% of a core.
v01.12 (shell/winwindows.cpp, shell/desktop.cpp): a whole-screen FRAME_SHM frame (0,0 to 1920x1080) is
held by its window (WinWindow::shm, slot, count; the one held before given back to the program); the
desktop loop's present_direct copies it straight onto the screen's back buffer (winwin_direct: the top
window is that full-screen one, not a popup; quick_frame_allowed: nothing of the desktop's over it; the
screen area not scaled), draws the pointer over it and flips: one copy. Anything else (winwin_patch,
winwin_draw, PIXELS for the window, a resize, remapping) first copies the held frame into the window's
pixels (shm_materialize); after direct frames the next drawn frame is a whole one (dirty). Settings >
Full-screen games shown directly (WINEPS4_FRAMES_DIRECT=0: off, live).

v01.12 A/B (logs/v01.12b): the switch made no difference: the same busy street 24-26 fps on and 23-31
off (the desktop 2.3 ms a frame direct vs 6.7). v01.11's 48-52 was a lighter place. In busy places
GTA's two job threads poll their locks ~90k/s (fast waits 680-900k calls a 10 s vs ~80k in light
ones), 39% of their samples in the syscall dispatcher, 34% in the kernel, 18% game code.

## v01.13: cheaper fast waits (2026-12-05)

- No signal blocking: ps4_ntsync.c's lock sets a thread-local "held" flag; Wine's int/quit/usr1
  handlers (signal_x86_64.c, after init_handler) call ps4ns_defer_signal, which notes the signal while
  the lock is held; the unlock sends the noted ones again (pthread_kill self). Two system calls less
  each operation. Settings > Fast waits: block signals (WINEPS4_SYNC_SIGMASK=1) = the old way.
- Polls: Wine's linux_wait_objs marks a zero timeout (args.pad = 1, no clock_gettime); ns_wait answers a
  poll nothing can meet without the lock or the clock. The profile line counts them ("polls answered
  without the lock") and says whether signals are blocked or deferred.

v01.13 (logs/v01.13): no hang, signals deferred. Driving 57-60 fps most of the run; the busy street
28-29 (v01.12: 24-26). Few polls fail (1.7k a 10 s answered without the lock): GTA's job threads take
and give back locks that are free (348k waits, 287k met at once), Windows mutexes used as critical
sections. Their samples now: 53% the syscall dispatcher page (the two sysarch FS switches of each
32-bit call), ~20% ps4_ntsync.c, 18% game code; the kernel's sigprocmask share is gone. What's left
is the 32-bit crossing itself: only a 32-bit fast path (the table mapped below 4 GiB, NtWait/
NtReleaseMutex/NtReleaseSemaphore/NtSetEvent answered in the 32-bit ntdll when no one waits) avoids it.

## v01.14: 32-bit fast path in wow64.dll (2026-12-05, untested)

- The table's layout, lock and object code moved into the Wine tree's include/wine/ps4_fastsync.h
  (no C library: raw FreeBSD syscalls, `long long` because wow64.dll is LLP64); port/ps4_ntsync.c uses it.
- The lock word is 64-bit: low half = holder (Unix thread: its kernel thread id from thr_self; wow64.dll:
  0x80000000 | Windows TID), high half = signals deferred while held. Contended waiters count in
  lock_waiters and sleep with _umtx_op WAIT (64-bit compare), 20 ms slices; dead-process holder freed after 2 s.
  ps4ns_defer_signal(sig, wintid) now checks the holder (signal_x86_64.c passes the TEB's thread id);
  the unlock re-sends them (Unix: pthread_kill; wow64: thr_self + thr_kill).
- wow64.dll (dlls/wow64/sync.c): NtWaitForSingleObject/MultipleObjects, NtSetEvent, NtResetEvent,
  NtReleaseMutant, NtReleaseSemaphore are met right there when nothing has to sleep: handle -> table id
  through ntdll's inproc cache (read without references: ids carry a generation), lock, take/set/release,
  wake sleepers (umtx from Windows code). Sleeping, alertable-with-nothing-ready, abandoned mutexes, cache
  misses and semaphore overflow go the normal way. Polls nothing can meet: answered without the lock.
- ntdll tells wow64 where things are through NtQueryInformationProcess class 0x5034 (PS4FS_INFO_CLASS).
- Settings > Fast waits for 32-bit programs (WINEPS4_FAST_SYNC_32=0: off); also off with
  WINEPS4_SYNC_SIGMASK=1. Server profile line adds "N calls of 32-bit programs served in their own code".
- wow64.dll is rebuilt by hand: make -j8 dlls/wow64/all in ~/wine-ps4-build/build/wine-wow64, copied to
  install/wine-wow64/lib/wine/x86_64-windows/ (old copy: ~/wine-ps4-build/wow64.dll.pre-v0114).

## v01.14 result: GTA IV crashed while loading; v01.15 fix (2026-12-05, untested)

- GTA IV died at 40 s with an access violation in 32-bit ntdll at the `ret $0xc` of a syscall thunk, reading
  0xF610 = the low 16 bits of esp: %ss was unusable. Cause: the PS4's AMD CPU leaves %ss's hidden attributes
  stale after SYSRET (Linux calls it X86_BUG_SYSRET_SS_ATTRS); 64-bit code doesn't care, but wow64cpu returns
  to 32-bit code with a far jump that keeps %ss. The Unix side never hit it because the dispatcher's way back
  (the sysarch FS switch: a full iret) reloads it. wow64.dll's raw syscalls (umtx wake/wait, thr_kill) didn't.
- Fix: include/wine/ps4_fastsync.h reloads %ss (same selector) after each syscall when built for Windows (_WIN32).
- v01.14 hit the fast path only twice before the crash (log logs/v01.14/wine.log): check the hit count in v01.15.
- package.sh's copy to out/ failed with ENOMEM again (WSL); recopied from ~/ps4kit-build/out by hand.

## v01.15 results (2026-12-05): WORKS, no crash

- GTA IV ran 12+ minutes, no faults. 32-bit fast path: ~10k calls/10 s while driving quietly, up to
  1.16M calls/10 s (116k/s) in the busy stretch; unix-side waits stay ~15-37k/10 s (the ones that sleep).
- Frames per 10 s (desktop quick frames): quiet driving 57-59 fps; busiest stretch 37-47 fps
  (v01.13's busy street: 28-30). GTA 55-62% of the 7 cores there.
- Busy stretch profile: main thread 78% in 32-bit code, 13% the syscall dispatcher page; DXVK thread
  12% the unix call dispatcher. The crossing is no longer the main cost: game code is.
- User: no hangs (pause, map, quit fine).

## v01.16: where GTA IV's threads wait for a core (2026-12-05, untested)

- v01.15's busy stretch: job thread 102062 stood ready with no core 38-48% of each 10 s; 102064 "ran" 78%
  of the looks but got 25% of a core's CPU; the app's threads together used ~4 of the 7 cores.
  Suspect: threads stuck behind each other or on core 6 (shared with the PS4's system), the kernel not moving them.
- Thread profile now adds, per thread, "ran on cores" (ki_oncpu) and "stood ready for cores" (ki_lastcpu),
  and a line per window: "cores running the app's threads: 0 x% ... 6 y%".
- Settings > Programs off the shared core (WINEPS4_PROGRAM_CORES=0x3f, default off): cpuset_setaffinity
  (488, CPU_WHICH_PID) at program start (program_priority), before Wine's threads; logged "kept to cores".

## v01.16 results; v01.17: 32-bit timer reads and yields without crossing (2026-12-05, untested)

- v01.16 (Programs off the shared core ON): busy 36-48 fps, quiet 54-56: no change. The core mask didn't hold
  (threads ran on cores 1-7 anyway; refused in some processes): setting removed from Settings in v01.17.
- The per-core lines: cores 2-7 85-95% "occupied", but ki_runtime says ~4 cores of work: one GTA thread is in
  yield loops (Sleep(0)) ~90% of the time; a real job thread still stands ready 43%. Main thread: 12% of its
  samples still in the syscall dispatcher.
- v01.17 (wow64.dll): NtQueryPerformanceCounter from rdtsc, scaled by tsc_mul = (1e7 << 32) / sceKernelGetTscFrequency
  and aligned with ntdll's monotonic_counter() when wow64 asks for the table (dlls/ntdll/unix/sync.c);
  NtYieldExecution and NtDelayExecution(0, non-alertable) do a raw sched_yield (331). Settings > Fast timer /
  Fast yields for 32-bit programs (WINEPS4_FAST_QPC=0 / WINEPS4_FAST_YIELD=0); both need the 32-bit fast waits.
  The profile line counts them ("timer reads and yields of theirs without crossing").
- GitHub: v01.16 pushed (identity scrub first, see memory pre-publish-scrub) and released with its pkg.

## v01.18: file read log (Bully)

Bully Scholarship Edition (Steam) under v01.17: starts, DXVK makes its d3d9 device and an 800x600 window, compiles
its shaders, opens ~1500 files, then from ~426 s makes no Vulkan calls; its main thread asks wineserver for a file's
fd ~4900 times a second (get_handle_fd; on the PS4 file fds are never cached because of the file budget's parking)
and does nothing else; its loader thread sleeps. Which file and what the reads return: unknown, hence
Settings > Diagnostics > File read log (WINEPS4_FILE_READ_LOG=1, dlls/ntdll/unix/file.c ps4fr_*): every 10 s the
handles asked for most, reads, bytes asked/got, reads at end of file, the pointer and size at the last read, and
server_get_unix_fd's callers (runtime addresses; NtReadFile/NtSetInformationFile/NtQueryInformationFile printed
to place them). Also: ps4_program_cores() no longer called (a WINEPS4_PROGRAM_CORES value saved under v01.16 stayed
in env.txt after v01.17 removed the setting). Untested.

## v01.19: the Library, a controller start screen (2026-12-08, untested)

A cover grid of the Windows games and programs, beside the desktop (not instead of it): Start menu > Library,
the Library icon on the desktop, or Settings > System > Start screen = Library (desktop.ini `start=library`;
Desktop stays the default). Also has v01.18's file read log (still untested).
- Sources (shell/library.cpp): Steam's appmanifest_*.acf in every libraryfolders.vdf path (fully installed,
  StateFlags & 4; Steamworks Common Redistributables 228980 skipped); /data/WinePS4/recent.txt (installers,
  Windows and Steam tools, /app0 and the Steam root filtered out); programs added by hand (Files or the desktop:
  right-click > Add to Library). /data/WinePS4/library.txt keeps them, tab-separated: program, hidden (removed),
  title (renamed), played (last start, for the order: last played first).
- Titles: the exe's version resource (ProductName, else FileDescription; exe_title in shell/exeicon.cpp), else
  its folder, else the file name. Steam games: the manifest's name.
- Covers, decoded once on a thread of their own and kept as 220x330 tiles: /data/WinePS4/covers/<appid, title or
  exe name>.jpg/png/webp/bmp, else cover.jpg/png next to the exe, else Steam's librarycache (library_600x900,
  library_capsule; a header.jpg banner on a darkened copy of itself), else the exe's icon on a tile of its colour.
  No downloads.
- Starting: Steam games run `steam.exe steam://rungameid/<appid>` (open_url, the path the desktop's Steam .url
  shortcuts take); others run_program as the desktop does. A new window hides the Library; when the started
  program's windows have been gone 4 s, it comes back (launchers in PAD_LAUNCHERS, Steam's own windows, don't count).
- Pad: D-pad or left stick moves (input_set_stick_dpad: the stick gives D-pad presses only while the Library is up),
  Cross starts, Triangle/Square/Options open the game's menu (Play, Open file location, Rename, Cover picture,
  Remove from Library; Add a program, Show removed items, Read the list again, Desktop), Circle goes to the desktop,
  L1/R1 page. Keyboard: arrows, Enter, Esc, F2 rename, Delete remove, F5 read again. Mouse: hover and click.
- Nothing drawn while idle (dirty flags; quick frames and the full-screen game copy are off while it shows).

## v01.20: Wine fixes for more games (2026-12-08, untested)

Aim: the games prospero-win (PS5 Wine, LGPL), OrbisDesk and playden-ps5 run, not only GTA IV and Bully. Wine tree:
- wineserver waits with kqueue (server/fd.c, FreeBSD 9 kevent from libkernel, a pipe self-test at start): woken
  with the ready descriptors only, not poll() over the whole table. Settings switch WINEPS4_SERVER_KQUEUE=0.
- Programs see the app's cores (ps4_app_cpu_count in port/ps4_wine_port.c: cpuset_getaffinity, WINEPS4_CPU_COUNT
  1-8 overrides) and a Jaguar layout in GetLogicalProcessorInformation(Ex): 4-core modules, 32 KiB L1i/L1d a
  core, 2 MiB L2 a module. NtYieldExecution = sched_yield.
- xaudio2: CreateSourceVoice's failure path left the voice's lock held (Proton).
- MESA_EXTENSION_MAX_YEAR=2001 for old OpenGL games that copy the extension string into a fixed buffer (Quake 2/3,
  RtCW, JK2/JA, CoD 1, MoH:AA, SoF2...; port/ps4_main.c program_env).
- prospero-win patches as they are: 1017 sock (send buffer size 0), 0893 decommitted 4 KiB pages in a 16 KiB host
  page are cleared, 0891 a re-protected image page reports PAGE_READWRITE (Chromium/CEF), 0894 narrow win32u
  syscall arguments extended (clang), 0892 DIB sections below the WoW64 limit, 0700 strmbase renderer waits
  without the filter lock (DirectShow video hangs), 0640 a drawing thread's surface flushed every 16 ms (videos at
  full rate), 0760 ws2_32 reads the FQDN once, 1049 NtWriteVirtualMemory on itself in-process (hookers), 0750
  winspool fails without a printing backend, 0969 msvcp90 ctype narrow as native, 0998 video memory within 32 bits
  (32-bit games), 1051 wintrust code-signing roots; 1001 d3dx9 effect compiler compiles a function of the source,
  1020 commit limit, 0456 swapchain pNext kept when scaling. Guards WINE_PS5_USER_DRIVER/__PROSPERO__ ->
  __PS4_WINE__. 0894 needed wine/asm.h and leaves out NtUserSetWindowFNID (a stub syscall in this tree).
- Ported by hand: 0981 builtin window classes registered without a once (a DllMain making a window hung Source
  games), 1052 D3DX11CreateShaderResourceViewFromMemory (was E_NOTIMPL), 0884+1019 folder change watching by
  listing watched folders (no inotify on the PS4; 1019 without its fd.c part, set_fd_watched_by_name is empty
  because our parking keeps fds with a queued wait). Settings switch WINEPS4_DIR_POLL=0.
- Left out: 0604 (stacks committed on demand): built for the PS5's direct memory, and a mistake breaks every
  thread's stack growth.
- Left out: 0962/0963 (vkd3d-shader fx_2_0 states, ps_1_x effect shaders): written for a newer vkd3d than ours.
- include/Makefile.in lists wine/ps4_fastsync.h (makedep stopped on it once a Makefile.in changed).
PE DLLs rebuilt by hand (make in build/wine-wow64, copied to install/wine-wow64/lib/wine).

## v01.21: HTTPS for Windows programs: Schannel on OpenSSL (2026-12-08, untested on the console)

Before: secur32 had no Unix half (GnuTLS isn't on the PS4): wine.log said "secur32.so: not built in" and "no schannel
support, expect problems" in every program that loaded secur32, and every HTTPS connection through WinHTTP, WinINet or
Schannel itself failed (Chrome's updater, launchers, Steam's WinHTTP calls). Programs with their own TLS (Steam's
bootstrapper: statically linked OpenSSL) were never affected.
- Which library: ps4-kit has no GnuTLS (it needs nettle, GMP, libtasn1; nobody built them); the sysroot has OpenSSL 3.5.0
  (libssl.a + libcrypto.a, CEMUPS4's build-deps.sh, linux-x86_64 target, PSChrome's recipe), already in the eboot for
  bcrypt's half (v00.54). OpenNOW-PS4 uses the same OpenSSL through curl. So: a new backend on OpenSSL.
- dlls/secur32/schannel_ps4.c (Wine tree 8ef18db): the 22 calls of schannel_gnutls.c on libssl, each session an SSL on
  a BIO of its own whose read/write go straight into schannel.c's SecBuffers (GnuTLS's pull/push: read_ahead off, so
  OpenSSL takes exactly the records schannel.c passes and input_offset/SECBUFFER_EXTRA stay right). WoW64 thunks as
  GnuTLS's. One SSL_CTX per credentials handle, made again only when the protocols change. ALPN (client and server),
  SNI (not for IP addresses), close_notify for ApplyControlToken, client/server certificates from a PRIVATEKEYBLOB
  (RSA, EVP_PKEY_fromdata), tls-unique, peer chain (leaf first), cipher/connection info as GnuTLS's values. DTLS builds
  but has no resend timer (untested).
- No checking of certificates in OpenSSL (SSL_VERIFY_NONE): schannel.c's callers check the chain with crypt32 on the
  package's roots (/app0/wine/share/ca-certificates.crt, or /data/WinePS4/ca-certificates.crt; 120 Mozilla roots,
  a superset of Ubuntu's 2026-11-30 list) and ECDSA through bcrypt's OpenSSL half.
- Random numbers: the sysroot's OpenSSL seeds from /dev/urandom, which port/include/config.h says the app may not
  open; the backend sets a RAND_METHOD on ps4-kit's getrandom (kern.arandom). Every RAND_bytes/RAND_priv_bytes (key
  shares, client random, nonces) goes through it.
- Protocols: TLS 1.0-1.3 and DTLS 1.0/1.2 offered to schannel.c, which enables 1.0-1.2 (Wine has no TLS 1.3 key in
  its protocol list); security level 1 makes OpenSSL 3.5 refuse TLS 1.0/1.1 and SHA-1 handshake signatures anyway;
  ChaCha20 left out (no ALG_ID for it). Cipher list DEFAULT:!CHACHA20, SSL_OP_ALL, no tickets, no session cache.
- Link: libssl.a before libcrypto.a on both images (wineps4.bin, wineps4-lite.bin); secur32.so in
  port/ps4_unixlibs.c (MODULE_WOW64).
- Settings > Diagnostics > TLS log (WINEPS4_TLS_LOG=0: off): "wineps4: tls: <program>: <server> TLSv1.2,
  ECDHE-RSA-AES256-GCM-SHA384[, ALPN h2]" per connection, or "<server> handshake failed: <OpenSSL's reason>".
- Test: tests/https-test.c + https-winhttp.c (Start > HTTPS test; /app0/wine/https-test.exe, then its 32-bit twin
  https-test32.exe --child): WinHTTP and InternetOpenUrl GETs of example.com, letsencrypt.org (ECDSA chain) and
  api.steampowered.com, results in C:\https-test.txt and a message box. On the PC: 12/12 OK on Windows 11; 12/12 OK in
  WSL's Wine 11 with this file and bcrypt/ps4.c built as Linux .so files against Ubuntu's libssl.so.3 (the PS4 code
  paths, PC Wine around them).
- app/build.sh, app/package.sh: WINEPS4_BUILD_DIR picks a build folder of its own (v01.21 was built from a git
  worktree there, while other sessions had unfinished changes in the shared tree).

## v01.22: .NET programs, XNA games and web views: Wine Mono and wine-gecko (2026-12-08, untested on the console)

Before: no Wine Mono and no wine-gecko anywhere. A .NET program (launchers in WinForms/WPF, XNA 4 games, many indie
games) ended at once ("Wine Mono is not installed", mscoree), and a program that shows HTML (the WebBrowser control,
iexplore, hh, launchers' news pages) drew nothing ("Could not find Wine Gecko").
- Versions: the ones this Wine asks for, WINE_MONO_VERSION 10.4.1 (dlls/mscoree/mscoree_private.h) and GECKO_VERSION
  2.47.4 (dlls/appwiz.cpl/addons.c); WineHQ's shared-install tarballs, wine-mono-10.4.1-x86.tar.xz (both bitnesses in
  one) and wine-gecko-2.47.4-x86/-x86_64.tar.xz. scripts/fetch-addons.sh downloads them (SHA-256 checked) into
  ~/wineps4-build/addons and unpacks them; never in git.
- Where: /app0/wine/share/wine/mono/wine-mono-10.4.1 and /app0/wine/share/wine/gecko/wine-gecko-2.47.4-{x86,x86_64},
  the first places Wine looks: WINEDATADIR (\??\Z:\app0\wine\share\wine; mscoree's get_mono_path_datadir, mshtml's
  find_wine_gecko_datadir). Nothing is installed per prefix and no MSI runs on the console. Mono's reference
  assemblies for compilers (lib/mono/*-api, 90 MiB) are left out; the package grows by ~355 MiB (Mono 144, Gecko 2x105).
- What Wine Mono's support MSI would put in a prefix (mscoree's DllRegisterServer installs it in a wineboot update,
  which the console never runs): the keys installers, launchers and Steam's redistributable checks look for ("NET
  Framework Setup\NDP\v4\Full" Install=1 Release=0x82348, XNA\Framework\v4.0, mscoree's classes, .NETFramework
  InstallRoot) and C:\windows\Microsoft.NET\Framework{,64}\v1.1/v2.0/v3.0/v3.5/v4.0 with machine.config and fake DLLs.
  fetch-addons.sh runs the MSI once on a copy of the PC's prefix (wine-wow64's msiexec /qn) and keeps what it added:
  the files (57, 9 MiB) and system.reg's new keys (89; scripts/reg-delta.py, the PC's device keys left out; user.reg
  and userdef.reg unchanged; no key the prefix had is changed), led by [Software\Wine\WinePS4\MonoSupport\10.4.1].
  The package has them in /app0/wine/mono-support; port/ps4_main.c add_mono_support appends the keys to the prefix's
  system.reg before wineserver loads it (wineserver merges a key that is named twice) and copies the files, whenever
  system.reg lacks that first key (a new prefix, a registry put back from the package, a newer Mono).
- Wine Mono 10.4.1 brings its own XNA 4: Microsoft.Xna.Framework*.dll 4.0.0.0 (XNA's public key) in its GAC as
  forwarders to WineMono.FNA (FNA 25.11) with FNA3D (SDL GPU, D3D11, OpenGL), FAudio and SDL3 in lib/x86, lib/x86_64:
  no XNA redistributable needed. Its WinForms hosts the real WebBrowser ActiveX (IWebBrowser2 on Wine's MSHTML).
- The JIT and the memory layer: Mono's code goes into VirtualAlloc'd PAGE_EXECUTE_READWRITE memory: anonymous, so
  port/ps4_wine_vm.c backs it with direct memory (system flexible where direct memory can't run code), the only kind
  that runs code here. Assemblies Mono maps with MapViewOfFile are fixed private file mappings: refused, so Wine reads
  them into memory (their full size counts); xul.dll (70 MiB) is a PE image, read in the same way.
- Tests (/app0/tests, Files > This PS4 > WinePS4 (/app0) > tests; README.txt there): tests/dotnet (C#, built with
  Windows' .NET Framework 4 csc by tests/dotnet/build.sh) dotnet-console(32).exe (20 checks: JIT, generics, LINQ,
  NullReferenceException from a fault, Reflection.Emit, compiled Regex, threads, Tasks, GC through 256 MiB, P/Invoke,
  files, XML), dotnet-winforms.exe (controls + GDI+ panel at 30 frames/s), dotnet-webbrowser(32).exe (WebBrowser with
  CSS, canvas and JavaScript; logs the page's script answer), xna.exe (32-bit XNA 4 game: 300 squares, a tone on Cross,
  Share ends; xna-d3d11/-vulkan/-opengl.exe force FNA3D's driver, xna64.exe 64-bit; first checks that XNA's own
  assembly names bind to FNA's types, as a real XNA game's references do); tests/browser.c (browser.exe: the
  WebBrowser control in a plain Win32 window through ATL's AtlAxWin, no .NET). All log to
  /data/WinePS4/dotnet-tests.log. The console test passes 20/20 in both bitnesses on Windows 11's .NET 4.8 and on the
  PC's Wine (wine-wow64) with this Wine Mono; there XNA's three assembly names bind to FNA's types too.
- Built from a git worktree of v01.21 (7835cd8) with this change only (WINEPS4_BUILD_DIR) and v01.21's copy of the PE
  DLLs (WINEPS4_HOSTWINE=~/wineps4-v0121-hostwine): no other session's unfinished work is in it. No Wine change.

## v01.23: Steam games without the Steam client; per-game settings (2026-12-08, untested on the console)

Before: a Steam game in the Library started only through steam://rungameid, so the Steam client (two to four of the
PS4's 7 processes, ~1 GiB) ran beside every Steam game. And every game got the same settings: Settings > Apps and
Diagnostics are global.

### Start without Steam (gbe_fork)
For games the user owns and installed through Steam on the console. The Library's Triangle menu on a Steam game has
"Start with Steam" (as before) and "Start without Steam"; its settings page says which one Cross does.
- gbe_fork (github.com/Detanup01/gbe_fork, LGPL-3.0), release-2026_09_27 (7103add), its regular steam_api.dll and
  steam_api64.dll, unchanged. It can't be built with MinGW (its interfaces are MSVC C++ classes with MSVC vtables), so
  scripts/build-gbe.ps1 builds it on the PC with Visual Studio 2026 (premake vs2026, MSBuild api_regular, Win32 + x64,
  release): clones the tag, its dependency submodules, then copies the DLLs to deps/gbe-out (git-ignored, never
  committed). Its dependency script runs 7-Zip on unquoted paths: the clone must be in a folder with no space
  (default E:\wineps4-build\gbe_fork). The DLLs are static (9 and 11 MiB) and import only Windows' own DLLs.
- package.sh copies them to /app0/wine/gbe/x32, x64 with LICENSE.txt and README.txt (WINEPS4_GBE: another folder;
  without them the package still builds, with a warning, and Settings > Apps says it isn't in this package).
- The game folder is never touched. Wine's ntdll (dlls/ntdll/loader.c steam_api_redirect, both bitnesses): when
  WINEPS4_STEAM_API_DIR is set, a load of steam_api.dll or steam_api64.dll by any name or path comes from that folder.
  wine.log: "wineps4: steam_api64.dll from C:\ProgramData\WinePS4\nosteam\<appid> (Start without Steam)".
- shell/nosteam.cpp, before each start: gbe_fork's DLLs into C:\ProgramData\WinePS4\nosteam\<appid> (again when
  the package's changed) and steam_settings there: steam_appid.txt; configs.user.ini with the account last signed in
  to this console's Steam (config/loginusers.vdf MostRecent: PersonaName, its SteamID) and the language the app
  manifest has; configs.app.ini with unlock_all=0 and only the DLC whose depots Steam installed (the manifest's
  InstalledDepots/*/dlcappid), and the game's folder for GetAppInstallDir.
- Which program: Steam's own launch options from appcache/appinfo.vdf (binary, versions 27 to 29; 29 keeps key names
  in a string table at the end): Windows ones without a beta branch, "default"/"none" first, server/editor/VR left
  out; then the folder's .exe files two levels deep, largest first, without installers, crash reporters and
  redistributables. The settings page can pick another; its working folder is Steam's (WINEPS4_WORKDIR: the program
  process chdirs there, port/ps4_main.c program_folder).
- The process gets SteamAppId and SteamGameId (gbe_fork reads them before steam_appid.txt).
- Saves: a game's own save files go where they always do (Documents, AppData, its folder). Steam Cloud files: with
  GseSavePath = C:\Program Files (x86)\Steam\userdata\<account ID>\, gbe_fork keeps them in
  userdata\<account ID>\<appid>\remote, Steam's own folder for them, so the game sees the same saves with or without
  Steam (and Steam syncs them when it next runs the game). gbe_fork's own settings go to userdata\<account ID>\settings
  there. If that account folder doesn't exist: C:\users\ps4\AppData\Roaming\GSE Saves\<appid>\remote. The desktop log
  line "start without Steam: appid ..., as <name> (<language>, N DLC), Steam Cloud files in ..." says which.
- Left as they are: games whose exe is wrapped by SteamStub (a .bind section: the DRM asks the Steam client itself)
  get a message to start them with Steam; nothing is unpacked. Achievement and stat definitions aren't generated
  (games that need them for their own menus may show none); no overlay, no multiplayer through Steam's servers.
- Settings > Apps > "Steam games without Steam" (WINEPS4_NOSTEAM=0 off): the menu item and the page's choice go grey.

### Per-game settings (profiles)
- /data/WinePS4/profiles/<program file name, lowercase>.ini (shell/gameprofile.cpp writes it, an empty one is deleted):
  [env] KEY=VALUE (an empty value takes a variable away for that program) and [dxvk] dxvk.conf lines. '#' and ';' are
  comments.
- port/ps4_main.c program_profile: in each program process before Wine starts, by the main program's name: [env] set
  over the desktop's, [dxvk] lines added to DXVK_CONFIG ("; " between them; DXVK 3.1.1 reads it as dxvk.conf).
  wine.log: "process N: <name>: per-game settings from <file> (n)". Settings > Apps > "Per-game settings"
  (WINEPS4_PROFILES=0) leaves them all unread.
- The page (Library > Triangle > Game settings; for a Steam game by the program it runs without Steam): Windows
  version (WINEPS4_WINVER, read by Wine's ntdll version.c: win11 ... winxp, Wine's own names), processor cores
  (WINEPS4_CPU_COUNT 1-8), Direct3D through DXVK or Wine's own (WINEPS4_DXVK), DXVK's frame counter (DXVK_HUD: off,
  fps, fps+frametimes, +gpuload, full), a frame cap (d3d9.maxFrameRate + dxgi.maxFrameRate), vertical sync
  (d3d9.presentInterval + dxgi.syncInterval), anisotropic filtering (d3d9/d3d11.samplerAnisotropy), any other dxvk.conf
  line, the 21 Settings > Diagnostics switches that act in a program's process (Default / On / Off each; Wine debug
  messages Off = the desktop's quiet WINEDEBUG list), any other environment variable, and "Remove this game's
  settings". Each change is saved at once and applies the next time the program starts.
- Controls: D-pad up/down rows, left/right (or Cross) change, Square or Triangle back to default (or remove a line),
  L1/R1 eight rows, Circle back to the grid; the pointer and a USB keyboard work too.
- Fixed in passing: with Settings > Apps > DXVK off, WINEDLLOVERRIDES (d3d8-11, dxgi builtin) was never set, because
  the desktop's winemenubuilder.exe=d already filled the variable; now it's added to it.
- Built from a copy of v01.22 (f4e17e9, with v01.21's HTTPS and v01.22's Wine Mono and Gecko) plus this change only
  (WINEPS4_BUILD_DIR=$PSB/build/wineps4-v0123), and the PE DLLs v01.21 and v01.22 shipped with this ntdll.dll
  (WINEPS4_HOSTWINE=~/wineps4-v0123-hostwine): no other session's unfinished work is in it. Wine tree 3b314e3.

## v01.24: games' videos and cutscenes: winegstreamer on FFmpeg (2026-12-08, untested on the console)

Before: intro movies and cutscenes that play through Media Foundation (the source reader, MFPlay, IMFMediaEngine,
the media session), DirectShow (quartz) or Windows Media (wmvcore) gave no picture and no sound. In Wine 11 all of
them go through one module, winegstreamer, whose Unix side is GStreamer; it was left out of the build
(DISABLED_SUBDIRS), so every decoder failed.
- Which module: mfsrcsnk's byte stream handlers give MP4/ASF/AVI/... to winegstreamer's own handler
  (CLSID_GStreamerByteStreamHandler) unless HKCU\Software\Wine\MediaFoundation\DisableGstByteStreamHandler is set;
  quartz's splitter for every container is winegstreamer's decodebin parser filter; wmvcore's reader is winegstreamer's
  wm_reader; the decoder MFTs and DMOs (H.264, AAC, WMA, WMV, MPEG audio/video, resampler, colour converter) are
  winegstreamer's too. All of them use its Unix calls: wg_parser (demux and decode to the format the program asks for)
  and wg_transform (one decoder fed by the program). winedmo (Wine's FFmpeg demuxer for Media Foundation, off by
  default) would serve only MF's sources, so it isn't built: one FFmpeg Unix side, not two.
- dlls/winegstreamer/unix_ffmpeg.c (Wine tree, new; Makefile.in builds it in place of unixlib.c and the wg_*.c
  GStreamer files, which stay in the tree unbuilt): the same 37 Unix calls on FFmpeg 7.1.1. libavformat demuxes
  through the PE side's read requests (wg_parser_get_next_read_offset/push_data), libavcodec decodes, swscale and
  swresample convert to what was asked (BGRA/BGRx, BGR, RGB15/16, NV12, I420, YV12, YUY2, UYVY, AYUV, P010, ...;
  bottom-up RGB flipped; float or integer PCM).
  Seeking, stream enable/disable, durations, tags. wg_transform takes the program's samples: H.264 Annex B
  (MFVideoFormat_H264) through av_parser in any chunk size, as h264parse took it; AVC1 with its avcC; AAC raw (with
  its AudioSpecificConfig) or ADTS; WMA/WMV with their extradata; stream changes reported as MF_E_TRANSFORM_STREAM_CHANGE.
  The muxer calls answer STATUS_NOT_IMPLEMENTED (no encoding). Both bitnesses (wow64 thunks as upstream's).
- Only the full image links it (app/CMakeLists.txt wine_module_unixlib winegstreamer, port/ps4_unixlibs.c, outside
  WINEPS4_LITE). The lite image (explorer, wineboot, Steam, launchers) has no winegstreamer and keeps the image-only
  FFmpeg (scripts/build-ffmpeg-img.sh).
- FFmpeg: scripts/build-ffmpeg-media.sh, ~/wineps4-build/ffmpeg-media, the desktop's picture decoders plus only the
  video decoders games use: H.264, MPEG-1/2, MPEG-4 part 2, VC-1, WMV 1-3, Theora; AAC, MP1/2/3, WMA 1/2/Pro, Vorbis,
  PCM; MP4/MOV, ASF, AVI, MPEG PS/TS, Ogg, Matroska/WebM, raw MP3/AAC/H.264, WAV; their parsers. From the RPCS3 port's
  FFmpeg tree, never changed: a hard-linked copy (~/wineps4-build/ffmpeg-media-src) with scripts/ffmpeg-media.patch.
- Memory (the patch): FFmpeg's libavutil tx linked the double and int32 transform lists and split-radix tables up to
  2^21 points: 16 MiB of zero-filled data (bss), charged whole to the app's flexible pool in every program process.
  Every decoder here uses float transforms of at most 8192 points, so the patch keeps only the float list, up to
  131072 points (the C codelets, the x86 asm and its codelet limits, a clamp in ff_tx_init_tabs). The full image
  against v01.23: code +3.2 MiB, data +56 KiB, bss +1.7 MiB (8.2 -> 9.9 MiB; it was +17.5 MiB without the patch:
  VLC tables of MPEG-4/MSMPEG4/VC-1/IntraX8, mp3's table_4_3, the float transform tables are what's left). The lite
  image is unchanged (+1 KiB). FFmpeg's buffers are allocated per video, only while one plays.
- The classes: the PC's prefix never registered winegstreamer's own classes (wg_* CLSIDs, the byte stream handler,
  the decodebin DirectShow filter, the media type byte patterns quartz matches files with); only Microsoft's stub
  CLSIDs were there. scripts/make-media-reg.sh runs winegstreamer's DllRegisterServer (regsvr32, both bitnesses) on a
  copy of the PC's prefix and keeps the delta (scripts/reg-delta.py; user.reg and userdef.reg unchanged): app/media/
  system.reg, 77 keys led by [Software\Wine\WinePS4\Media\1]. The package has it in /app0/wine/media; port/ps4_main.c
  add_registry_keys (add_mono_support, made general) appends it to the console prefix's system.reg once, when that
  first key is missing (desktop status "adding the video decoders' registry keys (once)").
- The DLL: once a prefix exists, Wine loads a builtin DLL only through its copy in system32/syswow64. The script also
  copies winegstreamer.dll into the PC prefix's system32 and syswow64; package.sh lists them in system32-from-lib.txt
  and the console copies them in on the first start of this version.
- Settings > Diagnostics: "Video playback" (WINEPS4_MEDIA=0: off, every video fails as before; wine.log says
  "wineps4: media: off" once per process) and "Video log" (WINEPS4_MEDIA_LOG=1: each file's streams and formats, the
  decoders, the frames they gave, FFmpeg's own warnings, why something failed; "wineps4: media: ..." in wine.log).
  Both are in the per-game settings page's list too.
- Test: Start > "Video test" (tests/mediatest.c, /app0/wine/mediatest.exe, mediatest32.exe; videos in
  /app0/tests/media, made by scripts/make-test-media.sh from a PS4 clip, never in git: test.mp4 H.264 1280x720 + AAC
  8 s, test.wmv WMV2 640x360 + WMA2, test.h264 raw Annex B). First without a window, 64-bit then 32-bit: the MF source
  reader on test.mp4 and test.wmv (RGB32 pictures and float sound: at least 200 pictures, the middle row not black, 5 s
  of sound; the 30th picture of test.mp4 saved as C:\mediatest-frame.bmp), the H.264 decoder MFT fed test.h264 in
  4 KiB pieces, a DirectShow graph on test.wmv (source, splitter, decoders, sample grabbers) run to EC_COMPLETE. Then on
  screen: test.mp4 through MFPlay (Media Foundation's media session, the EVR, the audio renderer), test.wmv through
  DirectShow's RenderFile (video renderer, DirectSound renderer). A message box lists every line (C:\mediatest.txt).
- On the PC: an ASan harness of the Unix calls (MP4 and WMV parsed and decoded, a seek, the WMV/WMA and H.264/AAC
  transforms, a stream change 1920x1080 -> 1280x720) has 0 failures, also against the patched FFmpeg; under PC Wine
  with this winegstreamer.dll and a PC build of unix_ffmpeg.c, mediatest's window-less tests pass in both bitnesses
  (241 pictures and 8.0 s of sound from each file, the MFT 241 pictures, DirectShow 241 pictures and 172 sound
  buffers). The on-screen part (EVR on DXVK, sound through the PS4) only runs on the console.
- Built from the main checkout (only this change uncommitted) on v01.23 (e6108ac); the PE DLLs are the shared install,
  which differs from v01.23's copy only by winegstreamer.dll x2. The shared Wine build tree's Makefile no longer lists
  dlls/winegstreamer in DISABLED_SUBDIRS.

## v01.25: hot files kept open in the programs (Bully, 2026-12-08, untested on the console)

Bully Scholarship Edition under v01.24 (Steam, kqueue server): Bully.exe starts, DXVK makes its d3d9 device and a
1920x1080 swapchain at 16242 s, then presents nothing (`0.0 flips/s, longest frame 35139.9 ms`) until it is closed at
16357 s. Its main thread takes 97% of the samples, 2% of them in 32-bit code, 72% in libkernel's system calls;
wineserver gets ~17000 get_handle_fd a second from it (94-97% of the server's time, 10.7 us each) and almost nothing
else. Same as v01.17 (4900/s then): on the PS4 no program kept a file in its fd cache (file parking: a file lent with
get_handle_fd stays open only until that thread's next request), so every read of a file first asks wineserver for it
and receives it over the socket. Bully reads one file a little at a time.
- server/fd.c fd_pin (wine ac51760): a parkable regular file asked for 32 times, each within 1000 server requests of
  the one before, is "hot": get_handle_fd answers it cacheable, it leaves park_lru and is never parked (pinned), as
  upstream Wine treats every file. The PS4 counts files opened, not descriptors (prospero-win measured it on the PS5,
  OrbisDesk on the PS4: dup, SCM_RIGHTS copies, pipes and sockets don't count), so the program's copy costs nothing;
  the hot files count against PARK_HIGH (park when open + pinned > 128, down to 100 - pinned), so the files open in
  wineserver stay as many as before. At most 32 hot files (WINEPS4_HOT_FILES=N, 64 at most; =0 none: Settings >
  Diagnostics > Hot files kept open, off = every read asks, as before). A hot file stays until its last handle closes.
- wine.log: "files: up to 32 hot files kept open in the programs" at the first ask, and the first 20 hot files by name
  ("files: a hot file kept open in the programs (N now, M so far): <unix name>").
- If Bully still shows nothing, its loop is not only slow: the File read log (Settings > Diagnostics) names the file,
  the read sizes and the reads at the end of the file.

## v01.26: stability fixes from Proton (2026-12-08, untested on the console)

26 commits from ValveSoftware/wine proton_11.0 (LGPL; Proton's own commits since "Release 11.0", 1679 of them,
sorted for crashes, hangs and memory), in wine 308eb1c; list and hashes in that commit's message.
- Crashes in calls games make: lstrcpyA (x64), OpenMutexW and SignalObjectAndWait with a misaligned stack,
  msvcrt _isatty (x64), RtlRaiseException's Dr0-Dr3/Dr7 left uninitialised (x64), RtlVirtualUnwind2 with NULL
  outputs, RtlWalkFrameChain past code with no unwind data, NtSetContextThread's MXCSR, mf's media session with a
  null stream (games' videos, v01.24), dsound capture Lock past the buffer, win32u GL client rect.
- Ending cleanly: a fault inside a system call after the process has started terminating aborts it (Proton
  CW-Bug 22206: such a fault used to leave the process hanging, and on the PS4 a hung process keeps one of the 7);
  winevulkan ends the program on an exception in the GPU driver's side instead of an assertion dialog (the
  checked-in loader_thunks.c converted: 383 calls); msvcrt's failed assert and _CALL_REPORTFAULT end the program as
  on Windows; UnhandledExceptionFilter asks for the debug port instead of PEB->BeingDebugged (games that set that
  flag themselves now get the crash trace).
- Hangs: WM_NCPAINT and FlashWindowEx's WM_NCACTIVATE are posted, not sent (a hung window of another process no
  longer stops the caller; Steam flashes its window when a game starts), WM_ERASEBKGND waits 1 s at most.
- Memory: LFH keeps as many block groups as a bin ever used (fewer frees and re-commits); a server memory leak in
  d3dkmt_share_objects; NtRemoveIoCompletion(Ex) with a zero timeout checks the port's signal state first (Steam's
  web helper polls ~1200 a second: each was a server request).
- Proton's per-game memory workarounds, off by default, in Settings > Diagnostics and on a game's own settings page
  (they act in the program's process: PAGE_TOGGLES): "Heap: delay frees" WINE_HEAP_DELAY_FREE=1 (use after free),
  "Heap: zero new memory" WINE_HEAP_ZERO_MEMORY=1 (reads of memory never set), "Heap: high addresses first"
  WINE_HEAP_TOP_DOWN=1. Each prints an "Enabling heap ... hack" err line in wine.log.
- Left out: Proton's crash dialog and winedbg changes (WinePS4 already ends a crashed program with a trace in
  wine.log, no debugger, v00.67 cff9836); the syscall stack guard (a 4 KiB guard page; the PS4's pages are 16 KiB,
  it would protect live stack); NtSuspendThread waiting (a server protocol change through our own in-process sync);
  the 32-bit-Wine reserved memory release (not built for WoW64); the kernel stack size option.
- PE DLLs rebuilt in build/wine-wow64 for x64 and i386 and put in the shared install (cp --remove-destination):
  ntdll, kernel32, kernelbase, msvcrt, crtdll, msvcr70-120, msvcrtd, ucrtbase, dsound, mf, winevulkan.
  Also has v01.25's hot files (Bully).

## v01.27: Steam's window waits during games; sound 80 ms ahead (2026-12-08, untested on the console)

v01.25's test (Bully from Steam, logs/v01.25): Bully runs (v01.25's hot files), but its sound broke up, Steam
"kept opening and closing", and the frame rate dropped now and then.

- Steam: it is already 2 processes (steam.exe + steamwebhelper.exe with --single-process, v00.49); what opened and
  closed was the web helper. Bully left ~660 MiB of the app's direct memory free; the memory guard (under 512 MiB)
  ended the web helper (1033 MiB of Wine's memory), Steam started it again at once, it loaded Steam's whole window
  again (back to 600-1000 MiB in 30-40 s, or ended itself with 0xE0000008, Chromium's out-of-memory) and was ended
  again 30 s later: 12 times in 5 minutes. A process's direct memory is its high-water mark (ps4_wine_vm.c keeps
  freed pages for itself), so a restart never gave the game anything for long.
- The frame drops: with nothing restarting, wineserver took 0-1% of a core; each web helper restart brought
  create_mapping calls of 11-20 ms each (25-47% of a core), and every program's request waited behind them.
- Fix: a launcher's web helper that starts while a game runs waits in its own process, after its launcher's
  CreateProcess returned and before any DLL loads (Wine's ntdll/unix/server.c ps4_web_helper_wait, between
  init_process_done and the first PE code), until no game runs; it checks once a second through
  NtQuerySystemInformation(SystemProcessInformation). A game: port/ps4_spawn_desk.c ps4_is_game_image, any program
  but Windows' own and its tools (background_programs), launchers and their web helpers (lite_programs), and
  installers, updaters and crash reporters by their names. wine.log: "steamwebhelper.exe waits while Bully.exe runs"
  and "goes on: no game runs (it waited N s)". Settings > Diagnostics > "Launchers' windows wait during games"
  (WINEPS4_WEB_HELPER_WAIT=0: off). The memory guard no longer ends a web helper under 128 MiB of Wine's memory
  (96 MiB flexible): a waiting one holds 30-50 MiB, ending it would only have Steam start it again.
- To check: does Steam leave the waiting web helper alone, or end it after a while and start another (each a
  "waits while" line)? Its window should come back when the game closes.
- Sound: Bully's music and voices are XACT (xactengine3_1 on FAudio), and FAudio asks mmdevapi for a 30 ms buffer
  (duration 3 x 10 ms) and fills it in 10 ms steps, so the desktop had 10-20 ms of the stream left whenever FAudio's
  thread came: "ran dry 1 times in a second" for 3 minutes (128 in all), "the program wrote last 9 ms ago". DirectSound
  keeps 80 ms since v00.84; XAudio2 and XACT games didn't.
  - wineps4.drv: a shared stream's buffer is at least 80 ms (WINEPS4_AUDIO_BUFFER_MS: 0 = what the program asks,
    or another number of ms up to 500); Settings > Diagnostics > "Sound: 80 ms ahead", also on a game's page.
  - FAudio's mixing thread (libs/faudio FAudio_platform_win32.c) asks for THREAD_PRIORITY_TIME_CRITICAL: 660 on the
    PS4, 40 above the game's other threads, still below the desktop and wineserver. PE DLLs rebuilt for x64 and
    i386: x3daudio1_0-7, xactengine2_0/4/7/9, xactengine3_0-7, xapofx1_1-5, xaudio2_0-9.
- Not changed: create_mapping's cost itself (12-20 ms for a DLL section, all of wineserver meanwhile); next if a
  game's own DLL loads stutter.

## v01.28: XACT streams read ahead (2026-12-08, untested on the console)

v01.27's test (logs/v01.27): Steam's web helper was ended once (369 s), the restarted one waited ("waits while
Bully.exe runs") and Steam left it alone to the end: no more reload loop. Bully's sound still "sucked": it ran
dry 17 times in 4 minutes (was ~1 a second), and the driver's late lines said "the program wrote last 59 ms ago"
28 times (69 ms 3 times): FAudio's mixing thread stood still for 50-70 ms at a time.
- Why: FACT (XACT in FAudio) reads a streamed wave's next buffer (a second of PCM or ADPCM: Bully's music and
  ambience, 36-55 KB from 549 MB and 174 MB wave banks) in FACT_INTERNAL_OnBufferEnd, a voice callback that the
  mixing thread runs. Bully streams its world from the same disk (a 1.38 GB file), so a read took 50-70 ms and
  the whole mixer, every voice, waited for it. 80 ms ahead (v01.27) covered most, not all; and it was a stall
  in the sound itself, not only at the PS4's port.
- Fix (libs/faudio, Wine b5d005c): each FACT engine has a "FACT stream reader" thread; when a streamed wave's
  buffer is submitted, the next one is queued for it and read into a second buffer of the wave
  (prefetchCache); FACT_INTERNAL_OnBufferEnd copies it from there when offset and length match, waits up to
  250 ms for one being read, and reads itself otherwise (as before). A wave being destroyed is taken out of the
  queue and waited for. WMA/xWMA waves are read whole once: not read ahead. Settings > Diagnostics > "Sound:
  XACT streams read ahead" (WINEPS4_XACT_READ_AHEAD=0: off; also on a game's page).
- FAudio_PlatformThreadPriority was a FIXME on Windows: FACT's API thread asks for HIGH "to match the audio
  thread" (it holds the engine's and voices' locks every 10 ms); now time critical, as the mixer since v01.27.
- To check: no "ran dry" lines for Bully, and the late lines (if any) far under 59 ms.

## v01.29: XACT streaming banks read where they start (2026-12-09, untested on the console)

v01.28's test (logs/v01.28): Bully ran about 30 fps and its sound never ran dry at the PS4's port (0 lines in
110 s, was 17 in 4 minutes), yet the sound still "sucked". So the samples themselves were wrong.
- Why: Bully's PLAYLIST/*.bin files (Music 549 MB, Speech 1.38 GB, Ambs 174 MB, Cuts 166 MB) are a "Hash"
  table (count, then hash/offset/size per entry: 263 in Music.bin, 40400 in Speech.bin) followed by one XACT
  streaming wave bank per track or line, 2048-aligned (Music.bin's first: WBND v44 "1-06_HoboNIS", 1 entry,
  ADPCM stereo 22049 Hz, wave data at +2048). The game calls CreateStreamingWaveBank with the file and the
  bank's offset. FACT_INTERNAL_ParseWaveBank read the header at offset + x, but its entries' PlayRegion offsets
  count from the bank's start and the wave reads (OnBufferEnd, and v01.28's reader) used them as file offsets:
  every track read from the file's first megabyte (the log's reads: Music.bin at 73728-737280, Speech.bin at
  0-36864, Ambs.bin at 18432-350208). Other tracks' data and the hash table played as ADPCM: noise. This is
  Wine bug 49696 ("Bully: Scholarship Edition has broken sound", open since 5.14; winetricks xact cures it).
- Fix (libs/faudio, Wine tree): FACTWaveBank keeps ioOffset (the streaming bank's offset in its file; 0 for
  in-memory banks, whose memory stream starts at the bank); both reads of a streamed wave add it. Settings >
  Diagnostics > "Sound: XACT banks read where they start" (WINEPS4_XACT_BANK_OFFSET=0: as before; also on a
  game's page). With the Audio log on, the first 6 such banks are logged ("streaming wave bank ... starts at N in
  its file"); FAudio_PlatformLogLine writes through __wine_dbg_output (OutputDebugString lines need WINEDEBUG).
- To check: those lines for Bully's banks at large offsets, and the file-read lines for Music.bin/Speech.bin
  at offsets spread over the files, not their first megabyte.

## v01.30: the Library is the start screen by default (2026-12-09, untested on the console)

WinePS4 opens in the Library (the cover grid of v01.19) unless Settings > System > Start screen says Desktop.
desktop.ini now keeps `start_screen=library|desktop`; an old `start=desktop` is not read, because v01.19-v01.29
wrote it whether or not it was chosen (an old `start=library` still counts). Circle in the Library goes to the
desktop as before. Also has v01.29 (XACT streaming banks read where they start), not yet tested.

## v01.31: the quick menu (2026-12-09, untested on the console)

The controller's touch pad + L1 + R1 (pressed together, once per press, in games too) opens a menu over
whatever is in front; the same buttons, Circle or OPTIONS close it. Items: Resume; Quit <game> (Cross twice:
SC_CLOSE as Alt+F4, and if its process still runs 6 s later it is ended as Task Manager's End task);
Controller: give it to <game> / back to the pointer (the L1+L2+R1+R2 choice, remembered); Type into <game>
(the PS4's keyboard, text to it); Library; Restart WinePS4 and Exit to the PS4 menu (Cross twice). The header
shows the clock and Windows' free direct memory. The game keeps running; it gets no buttons while the menu is
open, nor after until every button that closed it is let go (qmenu.hold_pads; keys-mode games' keys are let
go). D-pad or left stick moves, Cross picks; the touch pad or a mouse points and clicks (outside: resume).
- input.cpp: input_set_quick_combo (ORBIS bits, 0 off) sets Input.pad_quick; two of its buttons held keep the
  desktop's buttons still (the touch pad + L1 doesn't page the Library); Input.pad_raw = every pad's buttons.
- Settings > System > Quick menu: Change (hold the new buttons together 2 s; one button alone cancels; combos
  that clash with L1+L2+R1+R2 or OPTIONS+touch pad, as part or superset, are refused), Default, Off.
  desktop.ini quick_menu=0x<bits>|off. Also has v01.29 and v01.30, not yet tested.

## v01.32: the C: drive mended at start (2026-12-09, untested on the console)

A user's log (v00.96, a console named PS4-470): `wine: failed to open "C:\windows\system32\wineboot.exe"`, exit
code 0xc0000135 (STATUS_DLL_NOT_FOUND), explorer.exe the same 0.2 s later, then "Windows is ready" on a desktop where
nothing could run. ntdll's load_main_exe returns that when the path can't be found through dosdevices\c: and no
builtin is found either: the prefix had lost Windows' own files (or its c: link), while its version mark
(.wineps4-prefix) still said it was whole, so it was never copied again. Likely deleted over FTP, or never
written out when the console was switched off during a freeze (as v00.86's empty system.reg). The same log's
hang.log: the desktop waited 6 s in ps4_local_spawn (IpmWEf0, the PS4 starting a program he had clicked).
- port/ps4_main.c prefix_broken: at every start with a current mark, 15 files every start needs (system32's
  ntdll, kernel32, kernelbase, user32, win32u, wow64, start, wineboot, explorer, services, rpcss, winedevice;
  syswow64's ntdll, kernel32, kernelbase) are looked for through dosdevices/c: as Wine finds them (drive_c
  when there is no dosdevices yet: ntdll makes it with both links); missing or empty = broken.
- mend_prefix: every file of the package's prefix that is missing or empty is copied (copy_tree_missing: what is
  there stays, the user's changes too; a link where the package has a folder is left, not followed), every Wine
  DLL of system32-from-lib.txt that is missing or empty is copied even when .wineps4-system32 lists it
  (copy_system32_from_lib(repair)), and dosdevices' c: (missing or leading nowhere) and z: (missing) are made
  again (unlink only on the link itself). Then checked again: a toast says how many files were put back, or that
  it could not be mended (is /data full? Settings > System > Remove WinePS4's files). wine.log: "the C: drive is
  missing ...", "the C: drive: N files put back".
- wine_builtin_or_missing: an empty file counts as missing (it was "the user's own" and kept).
- The "updating Windows' DLLs" status is set once, not again after each failed copy.
- Settings > Diagnostics > "C: drive check" (WINEPS4_PREFIX_REPAIR=0: off). Tested on the PC with the functions
  built for Linux against a fake package (9 cases: two exes deleted, c: removed, drive_c gone with z:, empty DLL and
  win.ini, switch off, syswow64 gone, system32 a file, a second start quiet).

## v01.33: Wine configuration, and DLL overrides for each game (2026-12-09, untested on the console)

User: "if you could add more configurations like wine configuration to add dlls".
- Start: "Wine config" (C:\windows\system32\winecfg.exe: Libraries = DLL overrides for every program or, on
  its Applications tab, one; Windows version, drives, audio, graphics) and "Registry" (C:\windows\regedit.exe)
  pinned. Both were already in the package (system32-from-lib.txt), only not reachable. The five test programs
  went into one "Tests" pin, whose menu (open_menu "tests") starts each, so the pins stay two rows and the six
  recent programs keep their room.
- The Library's game settings page has "DLL overrides": a row for each DLL next to the game's program that Wine
  has its own of (game_folder_dlls: *.dll in its folder found in /app0/wine/lib/wine/{i386,x86_64}-windows,
  e.g. dinput8 for ASI loaders, d3d9, dsound, xinput1_3, version, winmm), and for each added by hand. Cross
  cycles Default / The game's own, then Wine's (n,b) / The game's own only (n) / Wine's own (b) / Wine's, then
  the game's (b,n) / Off (d); Square back to Default (takes it away). "Add a DLL override": the PS4's keyboard,
  a name (n,b) or name=mode.
- gameprofile: a [dlls] section, name=mode (lower case, no .dll). port/ps4_main.c program_profile keeps them and
  add_dll_overrides puts them in WINEDLLOVERRIDES after gpu_environment and program_env (DXVK off adds
  d3d8,d3d9,d3d10core,d3d11,dxgi=b): every entry already there loses the game's DLLs first, as Wine's loader
  sorts the entries and finds either of two for one name. wine.log: "process N: <exe>: DLL overrides ...
  (WINEDLLOVERRIDES=...)". Settings > Apps > Per-game settings off: none is read.
- Tested on the PC: the merge (6 cases: the desktop's winemenubuilder.exe=d kept, d3d9 taken out of the DXVK-off
  entry, D3D9.DLL vs d3d9, empty before) and the profile's [dlls] saved, read and deleted when empty.

## v01.34: GTA IV's video memory (2026-12-09, untested on the console)

User: "why VRAM is only 512MB in GTA IV ?", then "still I see 512MB" (v01.33; no commandline.txt next to GTAIV.exe).
GTAIV.exe 1.2 (image base 0xD90000), read from the console's copy:
- 0xDB0540 returns the video memory: a -availablevidmem argument (MB, shifted left 20) wins; otherwise
  0xDAF4F0's answer, and anything under 200 MB (0xC800000, 64-bit signed compare) becomes 512 MB (0x20000000).
- 0xDAF4F0: AMD's ADL first (0xDB05D0; no atiadlxx.dll in Wine), then DXGI (0xDAF7B0): the adapter whose output
  matches the Direct3D 9 monitor, GetDesc. All three fields are zero-extended to 64 bits. Dedicated video memory
  over 200 MB: the game takes DedicatedSystemMemory, which Wine's dxgi always gives as 0 (dlls/dxgi/adapter.c:186,
  "FIXME") -> 512 MB. 200 MB or less: SharedSystemMemory.
- Fix: WINE_D3D_CONFIG=VideoMemorySize=128 in GTAIV.exe's and EFLC.exe's processes (program_env; appended to a
  WINE_D3D_CONFIG the game page set, left alone when that names VideoMemorySize). Wine's dxgi runs on wined3d's
  OpenGL adapter, whose shared memory is half of GlobalMemoryStatusEx's total (directx.c:900, capped at 4 GiB - 1
  for 32-bit, directx.c:1810): about 2.6 GB. As DXVK's own GTA IV rule (dxgi.maxDeviceMemory = 128), which never
  applied here (GTAIV.exe uses Wine's dxgi for 1911.dll's Direct3D 12). Drawing stays DXVK's d3d9.
- Settings > Diagnostics > GTA IV video memory (WINEPS4_GTA4_VRAM=0: off). wine.log: "GTAIV.exe: DXGI's video
  memory 128 MB...". Risk: a 32-bit game; much higher view/detail distance may run out of address space.
- Today without a build: commandline.txt next to GTAIV.exe with -availablevidmem 2048.

## v01.35: GTA IV's video memory, 2048 MB (2026-12-09, untested on the console)

User on v01.34: "Now MAX is 318". The 128 MB route worked (wine.log: "GTAIV.exe: DXGI's video memory 128 MB"),
but the shared memory GTA IV then reads is half of GlobalMemoryStatusEx's ullTotalPhys, and that is 636 MiB on
the PS4: ntdll's virtual_get_system_info takes sysconf(_SC_PHYS_PAGES) (no sysinfo in the PS4 config), which the
PS4's libc answers with 636 MiB. The Wine test has printed "memory: 636 MiB total" all along (logs/), while
ullAvailPhys is the app's direct memory (get_performance_info's PS4 branch, up to ~3 GiB): every Windows
program sees less RAM than free.
- Wine (ntdll/unix/virtual.c, PS4 only): WINEPS4_PHYS_MB, when set (1-65536), is the total a process is told.
- The launcher sets WINEPS4_PHYS_MB=4096 for GTAIV.exe/EFLC.exe (with the GTA IV video memory switch on, unless
  the game page set it): video memory 2048 MB = RADV's device-local heap; less address space risk for a 32-bit
  game than the app's whole direct memory would give. wine.log: "... half of the 4096 MiB it is told the
  machine has".
- Left for all other programs: 636 MiB (Steam's web helper sizes its caches and V8 heap by it; changing it for
  everyone needs its own test).

## v01.36: the PS4's memory for all programs; profilers off in one press; syscall profile (2026-12-09, untested)

v01.35 tested: GTA IV's video memory reads 2048 MB (user: "it worked"). User: "yes do it" (all programs see the
real memory), "I want to improve the performance of all games including gta iv".
- Memory: ntdll's virtual_get_system_info (PS4) tells every program the app's direct memory (ps4_vm_memory_total,
  port/ps4_wine_vm.c: sceKernelGetDirectMemorySize, the total ps4_vm_memory_status already gave for the free figure),
  not sysconf's 636 MiB. WINEPS4_PHYS_MB still wins (GTA IV 4096). Chromium programs (chromium_memory_margin's list:
  Steam's web helper, browsers) get WINEPS4_REAL_RAM=0: 636 MiB as tested (Chromium sizes V8 heaps and caches by it).
  Settings > Diagnostics > Programs see the PS4's memory (WINEPS4_REAL_RAM=0 off), also on each game's page.
- GTA IV's profile (v01.35 log, 120 s, many diagnostics on): the app's cores 81-92% busy; DXVK's CS thread 88% of a
  core (half 32-bit d3d9.dll, 10% the syscall dispatcher page, winevulkan thunks 5%, RADV draw/state ~8%); main
  thread 78% (12% dispatcher page, rest game code); a job thread 77% + 35% ready with no core (game + d3d9.dll).
  wineserver ~2200 req/s, 4-5% of a core: winedevice.exe ~1300/s (HID reports: ntoskrnl's KEVENT waits make and
  close a server event each: create_event/get_inproc_sync_fd/close_handle ~320/s), GTA ~900/s. Builds are already
  -O3 (Mesa release, NDEBUG; wineps4 CMake Release); DXVK is the upstream 3.1.1 release.
- The console had 9 diagnostics on from earlier profiling: Code profile (ITIMER_PROF every 1 ms of CPU: ~4000
  SIGPROFs/s in GTA IV, each a signal frame and sigreturn, interrupting waits), Thread/Server profiles, Vulkan batch
  log, file read log, the shared code and 32-bit call tests, WINEDEBUG +seh,+loaddll,+process, and v01.16's stale
  WINEPS4_PROGRAM_CORES. Settings > Diagnostics > "Profilers and logs off" (diagnostics_off: DIAG_KEYS back to their
  off values, the stale core mask removed); the default-on light logs stay.
- Settings > Diagnostics > Syscall profile (WINEPS4_SYSCALL_PROFILE=1, also per game): ntdll sets every thread's
  syscall_trace, trace_syscall counts by id (ntdll and win32u tables), every 10 s "syscall profile of <exe>: N
  crossings (N/s): NtXxx n/s ..." (top 14). What wow64.dll's fast paths meet isn't counted. Next: the main thread's
  remaining crossings, from that line.

## v01.37: Ultimate Spider-Man's crash (no Documents on a first install); the D-pad in Files puts the pointer on the entry (2026-12-10, untested)

- Ultimate Spider-Man (Pro .137, fresh install over v00.99) crashed after its intro videos: page fault reading 0x34 in
  ntdll RtlEnterCriticalSection <- msvcr71 fseek <- USM.exe+0x3b1635. The game asks SHGetFolderPathA(CSIDL_PERSONAL)
  without CSIDL_FLAG_CREATE for My Documents\Activision\Ultimate Spider-Man\Save\, makes its save files Save0..2 with
  fopen(..., "a") and fseeks without checking: fopen failed, fseek(NULL). C:\users\ps4 had only AppData: the package's
  prefix has no drive_c/users, so make_user_folders' mkdir of users/ps4 and of every folder in it failed on a first
  install (Wine made AppData itself later, recursively). Now drive_c/users is made first, and wine.log says how many
  user folders were made or failed. The .90 had them from older versions.
- Files and the D-pad: up/down chose the next entry (arrow keys) but the pointer stayed, so Cross clicked whatever was
  under it. The pointer now goes to the chosen entry's name, and Cross on it (pointer not moved since) opens it, as
  a double click; moved by hand, Cross clicks as before.

## v01.38: GPU hang trace switch (2026-12-10, untested)

v01.37 tested on the Pro: the user folders were made (13), Ultimate Spider-Man got past its save files, the intros and
into the first level's in-game cutscene (S01_FaPr_IGC1), then a GPU hang at 72.8 s (submission 3914: 61 ordinary
draws, rect lists, tri lists and strips, DMA_DATA copies, nothing odd in the packets; no DRAW_INDIRECT_MULTI) and the
PS4 closed the app ~60 s later. (The desktop's thread also stood in libSceIme, IpmWSv0, after an IME flush error
0x80020003, once the GPU had hung.) Without trace ids the report can't say which draw the GPU stopped on:
Settings > Diagnostics > GPU hang trace (RADV_PS4_TRACE=1, also per game, in Profilers and logs off's list) turns on
the driver's per-draw trace ids and flight recorder (/data/Crema/gpu/flight). Next: the user's hang report with it.

Traced hang (v01.38, RADV_PS4_TRACE=1, the Pro): again ~10 s after S01_FaPr_IGC1.dat opened (submission 7347). The CP
wrote trace id 0x19 (the draw after it reached), then stood at the wait before the next render pass (FLUSH_AND_INV_CB_META,
PS/CS_PARTIAL_FLUSH, SURFACE_SYNC): a draw of the pass before never finished. That pass: a 256x256 RGBA8 target without
depth, one DRAW_INDEX_AUTO then 16 small DRAW_INDEX_2 tristrips (50-500 indices), VS = RADV vertex prolog 0x44ffbf0400
(s_setpc to main VS 0x44ff729200, longer than the 1 KiB mem-19.bin keeps: no loop in it), PS 0x44ffc2fa00 (179 dwords,
7 forward branches, no loop); the next pass 128x128. LLVM 18-22 can't disassemble GFX7 (bonaire); backward branches
scanned by hand. Not found yet; next: WineD3D for this game (Library page: Direct3D "Wine's own") to tell DXVK's
shaders from the rest, and code.bin keeping whole main VS bodies (s_setpc targets) for the next trace.

## v01.39: Wine's own Direct3D in 32-bit games (2026-12-10, untested)

Ultimate Spider-Man on Wine's own Direct3D (its page, to test the GPU hang without DXVK) crashed at once: wined3d's
chunk allocator maps buffers persistently (GL_ARB_buffer_storage); opengl32's wow64 side makes those through exported
Vulkan memory, vkGetMemoryFdKHR failed (-2) on the PS4, the map returned NULL and wined3d wrote through it (ucrtbase
memcpy). Wine (dlls/opengl32/unix_wgl.c, initialize_vk_device): on the PS4 that path says no, so GL_ARB_buffer_storage
is hidden from 32-bit programs (and GL capped at 4.3 for them, Wine's own rule) and wined3d maps buffers the ordinary
way. Settings > Diagnostics > OpenGL buffer storage for 32-bit games (WINEPS4_GL_BUFFER_STORAGE=1) puts it back.

## v01.40: Wine's own Direct3D draws (no pinned memory either) (2026-12-10, untested)

v01.39 on the Pro: Ultimate Spider-Man ran (videos, sound) on a black screen. With the Vulkan path off, opengl32's wow64
side took GL_AMD_pinned_memory instead: zink imports program memory as a GPU buffer (VK_EXT_external_memory_host),
radv's bo_from_ptr failed on the PS4 (ac_drm_create_bo_from_user_mem), wined3d's 64 MiB chunk (glBufferData) came back
empty: 800 "glTexSubImage2D out of bounds PBO access" and a glReadBuffer(GL_COLOR_ATTACHMENT0) error every frame. On
the PS4 neither path is used now (WINEPS4_GL_BUFFER_STORAGE=1 brings both back): buffer_storage is hidden from 32-bit
programs, GL 4.3 at most for them, and their maps are Wine's copies.

## v01.41: Wine's own Direct3D no longer waits 4.3 s a frame (2026-12-10, untested)

v01.40 on the Pro: Ultimate Spider-Man drew its first screen, then one frame every 4.34 s exactly (USM.exe ~2 cores
busy polling), reaching its intro videos after ~10 minutes. wined3d tests an event query's GL fence with
glClientWaitSync(sync, flags & D3DGETDATA_FLUSH ? GL_SYNC_FLUSH_COMMANDS_BIT : 0, 0): the game polls without the flush
flag, and zink only sends its batch when flushed (something else flushed every 4.34 s). wined3d (PE, rebuilt in
build/wine-wow64 for i386 and x64, cp --remove-destination into install/wine-wow64): the test always flushes;
Settings > Diagnostics > Wine's Direct3D flushes on query tests (WINEPS4_WINED3D_FENCE_FLUSH=0: Wine's way). The
glReadBuffer(GL_COLOR_ATTACHMENT0) error per frame is still there (open).

## v01.42: 32-bit OpenGL buffer maps copy only what they must (2026-12-10, untested)

v01.41 still drew one Ultimate Spider-Man frame per 4.34 s on Wine's own Direct3D. Thread and code profile: one
game thread 100% of a core, 98% in memcpy (wineps4.bin), the other 100% in wow64.dll waiting for it. wined3d without
ARB_buffer_storage maps a whole buffer object (glMapBufferRange(0, size, WRITE | FLUSH_EXPLICIT | UNSYNCHRONIZED))
for each lock, and Wine's wow64 copy path (opengl32 unix_wgl.c wow64_map_buffer: the driver's map is above 4 GB)
copied the whole buffer in from GPU memory (slow uncached reads) and the whole of it back at unmap. Now a write-only
map with GL_MAP_FLUSH_EXPLICIT_BIT copies nothing in and copies each glFlushMappedBufferRange range out as it is
flushed, nothing at unmap (the GL spec leaves unflushed bytes undefined). Read maps keep Wine's copies. Wine 247bb74.
Settings > Diagnostics > Light OpenGL buffer maps for 32-bit games (WINEPS4_GL_LITE_MAPS=0: Wine's whole copies).
v01.41's fence flush stays (harmless). wine.log says which way maps go once per program.

## v01.43: the hang recorder keeps whole vertex shaders (2026-12-10, untested)

v01.42 on the Pro: Ultimate Spider-Man ran at speed on Wine's own Direct3D and hung the GPU at the same place as on
DXVK (just before the first level's gameplay: waiting for 2061, completed 2060, submitted 2106). Two Direct3D paths,
one hang: the trigger is in the scene's draws or shaders as RADV builds them for the PS4, not in DXVK. The flight
recorder (RADV_PS4_TRACE=1) now also keeps the main VS (the address in SPI_SHADER_USER_DATA_VS_2/3 that RADV's
vertex prolog jumps to) in code.bin, and up to 16 KiB of each shader (was 4 KiB; mesa-gl commit "ps4 flight
recorder: keep the main VS"). Note: WinePS4 runs the Pro in NEO mode while the driver describes the base PS4's GPU
(2 SEs, 18 CUs; ac_ps4_info.h): IA_MULTI_VGT_PARAM then always has WD_SWITCH_ON_EOP=1 (safe), so likely not that.

## v01.44: the hang recorder keeps the hung submission (2026-12-10, untested)

v01.43 traced run on the Pro: GPU hang at submission 2290 (trace id 0x19 written), but the app went on submitting
to 2336 and the flight recorder's ring of 32 slots (ib/mem-N.bin, N = seq % 32) overwrote the hung submission's
files with 2322's. (v01.38's "256x256 pass" reading may have had the same problem: treat it as unproven.) Mesa
225140c: a submission whose slot still holds one the GPU hasn't finished is not recorded (progress.log says so once),
so ib-N.bin of the hung one (completed + 1) survives. The main VS dump (v01.43) stays.
Also in that log: a second USM.exe started while the first ran crashed at once (page fault at 0, USM.exe+0x36d84f):
the game run twice, not the hang.

## v01.45: why a Unity game's GPU memory was refused (2026-12-12, untested)

PROClient.exe (Unity 2023.1, 64-bit, Direct3D 11 on DXVK 3.1.1) on the Pro with v01.44: started twice (processes
150 and 152 overlapped; the second waited for the GPU). In each, DXVK's first device was made and used (descriptor
heap 8 MiB, 64 MiB chunk...), then the game made a second D3D11 device and DXVK's first allocation on it failed
("DxvkMemoryAllocator: Memory allocation failed, Size 256, Mem types 0,2,3,5"; heaps 1 GiB 0 allocated / 2 GiB
8 MiB), Unity printed "Crash!!!" and d3d11.dll read 0x78 (null) 4 s later: 0xC0000005. RADV printed no failure
(radv/amdgpu's own message, ac_drm_bo_alloc's): its last line was a VA reservation with no buffer after it.
Not known yet whether DXVK called vkAllocateMemory at all. Mesa e9021c6: radv_alloc_memory logs each failure
(VkResult, size, type, flags; first 32 a process) to wine.log, so the next run tells DXVK-side from driver-side.

## DLLs and Direct3D versions (2026-12-12, in the next build, untested on the console)

User: the goal is people choosing Wine versions, adding the DLLs they want through Wine's configuration, and
winetricks-like installs; part 1 first (own DLLs, DXVK/VKD3D versions), then tricks, then Wine versions.
- Library menu > "DLLs and Direct3D versions" (shell/d3dversions.cpp, the game page's machinery with
  gpage.versions): per kind (DXVK = Direct3D 8-11, VKD3D-Proton = Direct3D 12) the choice for every program
  (env.txt WINEPS4_DXVK_VERSION / WINEPS4_VKD3D_VERSION), the downloaded versions (Square twice: delete; which games
  use each), "Download a version" = GitHub's releases list (api.github.com, 60 lists an hour without an account),
  then a row per release; Cross downloads the .tar.gz (DXVK) or .tar.zst (VKD3D-Proton) with libcurl (sysroot,
  OpenSSL, the package's CA bundle), unpacks only root/x64|x32|x86/*.dll into /data/WinePS4/d3d/<root>.part, then
  renames it to /data/WinePS4/d3d/<root> (x86 -> x32) with a version.txt. "Your DLLs": what is in /data/WinePS4/dlls
  (made with a README on first look; any depth to 4), each with its bitness from the PE header.
- A game's settings page: "DXVK version" (Default = the one for every program / the app's own 3.1.1 / downloaded
  ones), "Direct3D 12" (Wine's vkd3d / VKD3D-Proton versions), "Download other versions" (opens the page, Circle comes
  back), and "Your DLLs": Used / Not used for each. Saved in its profile's [env]: WINEPS4_DXVK_VERSION,
  WINEPS4_VKD3D_VERSION (empty value: the app's or Wine's own even when every program has another),
  WINEPS4_USER_DLLS (console paths, ';' between). Like all [env], they pass on to the programs it starts.
- port/ps4_main.c dll_files_environment (every process, after program_env): WINEPS4_DLL_FILES = the user's DLLs,
  then VKD3D-Proton's, then DXVK's (not with WINEPS4_DXVK=0), as Z:\ paths; each name gets a n,b override in
  WINEDLLOVERRIDES unless the game's [dlls] has one (Wine otherwise prefers its own builtin of d3d12, d3d10...);
  DXVK's usual five keep their registry overrides (GTA IV's builtin DXGI stays). wine.log: "process N: X: n DLL files
  in place of the system's (WINEPS4_DLL_FILES=...)".
- Wine ntdll loader.c ps4_replace_system_dll (PE ntdll, both bitnesses): after find_dll_file's search, when the
  search ended in system32/syswow64 or found nothing, or the path given was into those folders, the first listed file
  of that name and the process's bitness is loaded instead; a copy found anywhere else (next to the program) stays.
  wine.log: "wineps4: d3d9.dll from Z:\...". KnownDLLs (kernel32, user32, ...) are not replaced.
- Tested on the PC: the downloader (60 DXVK and 24 VKD3D-Proton releases listed; dxvk-3.2.1, dxvk-1.10.3 with
  d3d10/d3d10_1, vkd3d-proton-3.2 downloaded and unpacked); the loader under the host build's Wine, 64- and 32-bit:
  a bare name, a system32 path, LoadLibraryEx SEARCH_SYSTEM32 and a DLL only in the user's list all take the listed
  file, a DLL listed only for the other bitness stays the system's, a copy next to the program comes first.
  (Wine server/inproc_sync.c: NTSYNC_IOCTL falls back to ioctl, so the Linux host build's wineserver builds again.)
- Not known yet: whether downloaded DXVK versions newer than 3.1.1 run on the PS4's RADV, and whether VKD3D-Proton
  (Direct3D 12) does at all on this GPU.

## v01.46: Unity's shared texture (PROClient), Ultimate Spider-Man's GPU freeze (2026-12-12, untested)

PROClient.exe, found: the crash is in DXVK's DxvkImage constructor (d3d11.dll+0xde21f reads the null allocation's
+0x78), so the failing 256-byte allocation was an image's, and RADV never failed (v01.45's radv_alloc_memory message
stayed silent). Unity's second D3D11 device (feature level 11_0) makes a shared texture (D3D11_RESOURCE_MISC_SHARED)
at its start: DXVK allocates it with VkExportMemoryAllocateInfo and a dedicated allocation; win32u's vkAllocateMemory
turns the export into an fd export (VK_KHR_external_memory_fd), RADV allocates fine, then vkGetMemoryFdKHR ->
ac_drm_bo_export(dma-buf) returned -ENOSYS on the PS4, so win32u went to its failed label (a WARN nobody sees,
VK_ERROR_OUT_OF_HOST_MEMORY), every memory type failed the same way, DXVK logged "Memory allocation failed" and
handed Unity a null image. Every shared Direct3D resource under DXVK failed like this.
- Mesa (ac_ps4_drm.c): a dma-buf export is now an fd of anonymous shared memory (shm_open SHM_ANON by its system
  call, one 16 KiB page) holding a note (magic, pid, bo handle, bo pointer). Import reads the note back (mmap); in
  the same process it is the same buffer at the same GPU address (direct memory can't be mapped twice, EBUSY), so
  radv_amdgpu_winsys_bo_from_fd skips the VA range and map. An exported buffer is never unmapped or freed (either
  side may still use it; shared resources are few). Another process's fd: -ENOSYS (no sharing across processes).
  set_metadata now keeps RADV's tiling description and query_info returns it, so an imported image gets the
  exporter's layout. wine.log: "radv/ps4: bo N (... bytes at ...) shared as fd F: kept for the process's life",
  "radv/ps4: import of fd F: a buffer this process shared" (16 lines each at most).
- Wine (win32u vulkan.c): the failed label is an ERR with the size, memory type and whether it was an export or
  import, so a refused shared resource shows in wine.log.

Ultimate Spider-Man (WineD3D on Zink, both captures): the CP waits in a PS_PARTIAL_FLUSH / SURFACE_SYNC after
trace id 0x19; still outstanding are draw 8 (a layered meta clear, SPI_PS_INPUT_ENA 0x80) and draws 9-0x19 (skinned,
primitive ID exported, PS input 0x6080 = LINE_STIPPLE_TEX + ancillary + sample coverage), their first appearance in
the frame before the first big gameplay frame. Draws with PS input 0x2 / 0x6020 finished. Mesa 26's
radv_compute_spi_ps_input gives a pixel shader with no PERSP/LINEAR input LINE_STIPPLE_TEX as the required dummy
(tested only on Navi); LLVM's PS4 compiler and older Mesa used a barycentric pair. Not proven to be the cause (the
layered clear's layer export, the coverage-only PS and a pipelining hazard are still candidates).
- Mesa: on GFX7-9 the dummy is PERSP_CENTER (radv_shader.c); RADV_PS4_SAFE_PS_INPUT=0 gives Mesa's choice back
  (in the shader cache key, so neither reuses the other's shaders). Settings > Diagnostics "Safe pixel shader inputs".
- Mesa: with the GPU hang trace on, every draw ends with its PS/CS partial flush before its trace id is written
  (radv_cmd_buffer_after_draw), so the last id in a hang report is the last draw that FINISHED, not the last one
  reached. RADV_PS4_TRACE_WAIT=0 (Settings > Diagnostics "GPU hang trace waits for each draw") marks as before.

## Windows components, winetricks-like (2026-12-12, v01.47, untested on the console)

Part 2 of the user's goal (Wine versions, own DLLs, tricks). Library menu > "Windows components":
- The list is a catalog: app/tricks/tricks.txt (/app0/wine/tricks.txt) plus the user's /data/WinePS4/tricks.txt in
  the same form (same id: theirs replaces ours; problems are listed on the page). Each [id] has title, about,
  file = <saved as> <size> <sha256> <https address>, installed = <folder>/<file> checks (any case, * ?; passes when a
  match is not a "Wine builtin DLL" file), and steps: run, extract, copy, font, override, regsvr32. Folders: system32,
  syswow64, fonts, windows, programs, programs32, temp, downloads.
- 15 components, steps and checksums from winetricks (all 28 files downloaded on the PC, all sha256s match
  winetricks'; the VC 2015-2022 aka.ms links resolved to their fixed download.visualstudio.microsoft.com addresses):
  vcrun2005, 2008, 2010, 2012, 2013, 2022 (2015-2022: msvcp140/msvcp140_2 copied by hand from the a10/a12 cabinets,
  as winetricks does, since the installer leaves Wine's newer ones), d3dx9, d3dx10, d3dx11, d3dcompiler_43 (all from
  directx_Jun2010_redist.exe, 100 MB, one download for all), d3dcompiler_47 (SDK cabinets), xact (32 + 64-bit,
  regsvr32'd), physx 9.23.1019, openal (oalinst.zip), corefonts (11 fonts, registered).
- Cross on one: d3d_download_files (shell/d3dversions.cpp, the versions' job and progress) downloads what
  /data/WinePS4/tricks/downloads lacks, checks size and sha256 (own SHA-256, no OpenSSL headers needed), then the
  desktop writes /data/WinePS4/tricks/job.txt (id, title, step= lines) and launches /app0/wine/tricks.exe with it
  (launch() now gives the pid; ps4_shell_program_exited flags its end). tricks.exe (app/tricks/tricks.c, mingw 64-bit,
  Wine's zlib for .zip) does the steps: cabinets with cabinet.dll's FDI, found anywhere in a file ("MSCF" header
  checked; self-extracting programs, Burn bundles), .zip stored/deflated, msiexec for .msi, exit codes 0/1638/1641/
  3010 are fine, 30 min per program; writes status.txt (shown on the page), result.txt and tricks.log (appended).
  Done: installed.txt gets the id and date; the page re-checks.
- Installed already: Cross twice to put it in again. Downloads kept; "Delete them" (Cross twice) frees them.
- Tested on the PC (host Wine build, a fresh prefix): every component installs (exit 0) and its check passes. What
  stays Wine's: msvcr90 in winsxs (same version as Wine's assembly: vcrun2008's check is mfc90), msvcr120 (Wine's is
  newer); winetricks on Linux is the same. PhysX goes to Program Files (x86)/NVIDIA Corporation/PhysX/Common. The
  desktop side (catalog, checks against that prefix, downloads, a wrong checksum, a bad file name, results, the
  user's catalog) tested with the PC build of tricks.cpp + d3dversions.cpp.
- Not known yet: whether installers run on the console (msiexec, Burn bundles: more processes at once), how long the
  100 MB DirectX package takes to read from /data.


## v01.48: the Pro's GPU froze at quickly linked draws: primitive IDs (2026-12-12, untested)

v01.46 on the Pro (with the GPU hang trace on): PROClient got past its shared texture (radv/ps4: "bo 27 ... shared as
fd": v01.46's fix works) and ran, then the GPU hung at 113.5 s on its first real 3D frame (submission 9; "GPU hang?
waiting for 9, completed 8, submitted 10"). The picture stood from then on (the user: "froze"), while the CPU side,
the network and FTP went on (wine.log past 311 s; Unity's process ~10% of a core to 160 s, then idle), and the PS4
never closed the app; the user restarted it. The logs were fetched first (wine.log is truncated at every start).
- The per-draw wait (v01.46) named the draw: trace id 0x24 written in the last chained command buffer, the
  DRAW_INDEX_2 after it (14472 indices, triangle list, not instanced) never finished.
- That draw was the submission's only one from a quickly linked pipeline (DXVK uses graphics pipeline libraries:
  "Graphics pipeline libraries supported"): RADV's vertex input prolog (0x44fffb0200: three buffer_load_format, then
  s_setpc to the main VS), a main VS that exports the primitive ID (param 2, VGPR_COMP_CNT 2), a PS reading 2
  interpolated values + one texture and jumping to the colour epilog (0x44fffe7100: two cvt_pkrtz, exp mrt0, end).
  Decoded from flight/code.bin (scripts/gcn7-outline.py): no loop, no store, no atomic, nothing that can wait. The PS doesn't read the primitive ID at all.
- Why the VS exports it: RADV compiles a pipeline library's VS without its PS and then exports the primitive ID
  unconditionally (radv_shader_info.c: "export unconditionally when the next stage is unknown"), so the VGT is told
  to generate primitive IDs (VGT_PRIMITIVEID_EN 1, VGT_GS_MODE scenario A) for every quickly linked draw.
- State unique to that draw: primitive ID generation, the prolog, the epilog, and the PS's ancillary + sample
  coverage inputs (SPI_PS_INPUT_ENA 0x6002). Everything else (late VS alloc, sample locations, PA_SC_MODE_CNTL_1)
  was the same in draws that finished. Ultimate Spider-Man's traced hangs on DXVK (v01.38, v01.43-v01.45) were at
  the same kind of draw: prolog, primitive ID, ancillary + coverage. Its v01.42 hang on Wine's own Direct3D (Zink,
  which can link pipeline libraries too) wasn't traced.
- The only fixed-function difference is primitive ID generation. The Pro runs WinePS4 in NEO mode (4 shader
  engines) while RADV is told it has the base PS4's 2 (ac_ps4_info.h), so IA_MULTI_VGT_PARAM is 0x0010007f
  (WD_SWITCH_ON_EOP 1, SWITCH_ON_EOI 0, PARTIAL_VS_WAVE 0): the settings 4-SE GFX7 GPUs (Hawaii) get for these draws
  (SWITCH_ON_EOI, PARTIAL_VS_WAVE_ON, PARTIAL_ES_WAVE_ON) were never set. Not proven: v01.27's Bully run (DXVK with
  pipeline libraries, 69000 submissions, no hang) started with 4208 MiB free, which looks like the Pro; if it was,
  quickly linked draws with primitive IDs can run there. GTA San Andreas' runs (3504 MiB free) were on a base PS4.
- Fix (Mesa wineps4-gl): on the PS4 the VGT generates primitive IDs only when the bound pixel shader reads them
  (radv_emit_vgt_gs_mode; the VS's VGPR2 then holds InstanceID/StepRate1, exported into a parameter nothing reads),
  and a pipeline whose PS reads them gets SWITCH_ON_EOI + PARTIAL_VS_WAVE (+ PARTIAL_ES_WAVE, which RADV adds with
  SWITCH_ON_EOI) in radv_compute_ia_multi_vgt_param. Settings > Diagnostics > "Primitive IDs only where read"
  (RADV_PS4_PRIM_ID_SAFE=0: as upstream; also on a game's page).
- If it still freezes: Settings > Diagnostics (or the game's page) > "Quick shader linking" off = RADV_DEBUG=nogpl:
  no pipeline libraries, so no prolog, epilog or unconditional primitive ID (new shader combinations then stutter).
  A freeze with it off rules out the whole quickly linked path.
- The "whole PS4" freeze was the GPU's: the screen stopped with it, everything on the CPU went on. In v01.38 the PS4
  closed USM ~60 s after its GPU hang; this time it never closed the app. Fixing the hang avoids it.
- scripts/gcn7-outline.py <code.bin> [va...]: the outline of a PS4 shader from the hang recorder's code.bin (formats,
  memory, waits, exports, jumps, backward branches; LLVM 18-22 disassemble only GFX8+). No va: the recorded addresses.

## After v01.48 (2026-12-20) - smaller full-screen frames and shared frame slots

- #49 (Unreal Tournament, Hitman 2). When a top-level client covers the 1920 x 1080 display and
  Vulkan or OpenGL presents a smaller frame, the desktop now centers it at the largest size that
  keeps its aspect ratio. A 640 x 480 frame should occupy 1440 x 1080 with 240 pixels on each side.
  A small window stays small. A game that already sends black borders inside a 1920 x 1080 frame
  needs a separate diagnosis. Check the two games on hardware with shared frames on and off.
- Two full-screen windows in one process could each hold a slot, leaving none for the next frame.
  Keep only the latest window's slot and save the other's pixels before giving its slot back.
  A partial update also retires the held frame so direct display cannot show stale pixels.
- Serialize producers through frame notification. Otherwise a second presenter could unmap the
  first one's slots during a resize or write the same queued socket buffer.
- tests/display.cpp exercises both transports on the host. Rebuild with the updated wineps4.drv
  overlay and matching port/include/ps4_display.h.

## Kernel stability review (2026-12-20)

- logs/v00.42/klog-now.txt:532 records a kernel-mode page fault. Lines 644-662 show the
  sandbox still in use at unmount. The old forked children could outlive the app. Keep direct
  memory out of processes outside the app. WINEPS4_OUTSIDE=0 disables the extra processes at
  the cost of fewer Windows programs running together.
- logs/v00.81/klog.txt:179,662,838 records two Game Close events and a kernel-mode fault.
  The launcher-to-game GPU handover is suspect. The current wait is 5 seconds by default,
  with two submit-done calls separated by 2 seconds on the next open. Neither proves reset
  completion. end_gpu treats both idle and timeout from ac_ps4_quiesce(1500) as GPU use.
  Check the RADV process-end line for queued work and submitted/completed counts. A timeout
  warrants investigation. A frozen picture alone does not establish a kernel fault (v01.48).
- port/ps4_wine_vm.c now returns direct pages to the free list only after a successful unmap,
  stops fixed replacements on unmap failure, checks protection changes during code migration
  and rejects invalid ranges before page table access. Previously a failed unmap could leave
  a live mapping of memory offered for reuse or release at exit. No archived trap establishes
  that this happened. tests/vm-release.c simulates failures on the host.

## v01.50: Pro .137, PROClient and Ultimate Spider-Man (2026-12-20)

- v01.49 crash.log: SIGSEGV at 0x6123b587 (ps4_progress_thread, reading the trace ID).
  The fault address 0x43fb274000 matches PROClient's BO 18 at 20.17 s. The desktop
  recorded no exit code at 121.08 s. Unity may have already started shutting down.
  The flight recorder kept a pointer for the process lifetime even when the device
  owning it was destroyed. patches/mesa-ps4-trace.patch uses the mapped CPU pointer,
  locks through each read, and detaches the matching pointer before freeing the BO.
  scripts/build-mesa-gl.sh applies the patch. tests/trace-lifetime.py checks simultaneous
  sampling and teardown, including destroying an older device after a newer one starts.
- USM.exe used WineD3D over OpenGL/Zink. 803 GL_INVALID_OPERATION messages, then
  GPU completed 2025, submitted 2071. ib-10.bin holds submission 2026, trace 23
  after a 32x32 draw, before the next 4x4 draw's marker. The PS uses a buffer load
  (0x44fffe7600). This does not identify a faulty instruction.
- .137 profiles: unset RADV_PS4_TRACE for both games. For USM also unset WINEPS4_DXVK
  to use the selected DXVK 3.2.1 and set RADV_DEBUG=nogpl. Retest past the first
  S01_FaPr_IGC1.dat sequence. This bypasses the observed WineD3D path. The underlying
  GPU hang remains unconfirmed until a console run. Retest PROClient past two minutes
  and through exit, then enable tracing to exercise the fixed path on v01.50.

## v01.51: Pro .137, texture uploads and Windows components (2026-12-21)

- The new v01.50 session started USM.exe with DXVK 3.2.1. At 45.08 s it read
  S01_FaPr_IGC1.dat. At 54.41 s RADV reported 2852 completed and 2865 submitted.
  DXVK timed out at 57.41 s. gpu-hang.txt for 2853 contains graphics copies
  through a mip chain (256 down to 1), including CB_COLOR0_INFO 0x70430 as
  in the v01.49 WineD3D hang. The saved flight trace still describes 2026,
  so it cannot identify the exact draw in 2853. crash.log was byte-identical
  to the v01.49 one. No PROClient run in this log.
- The per-game switch Compute texture uploads (RADV_PS4_COMPUTE_UPLOAD=1)
  routes single-sample color buffer-to-image uploads on the general queue
  through RADV's compute implementation. Off by default. Enabled in the
  USM.exe profile on .137 for testing. Check that the game gets through
  that first movie and into play. Verify textures and frame times.
- Keep previous wine, crash and hang logs with a -prev suffix. A crash file
  from another session could otherwise look like a new fault.
- Game settings > Windows components reads PE32/PE32+ imports including
  delay loads, then shows matching recipes first. tests/components.cpp
  covers both architectures, delay imports, the catalog and invalid input.
- On a new host Wine prefix the bundled VC setup wrappers failed. Extract
  their MSI packages and cabinets and use msiexec directly. VC 2008 uses
  USING_EXUIH_SILENT=1 and 2012 onward NOVSUI=1. Verified all six versions
  from 2005 to 2015-2022 and D3DCompiler 42 using tricks.exe under host Wine.
  Also tested DLL-only alternatives for 2012, 2013 and 2015-2022 in a fresh
  prefix. Full setup and DLL-only have different registration behavior.
  Recheck both architectures before reporting successful installation.
  Console installer behavior and the GPU workaround still need hardware tests.

## v01.52: audit of the GPU hangs, the console freeze and games that don't run (2026-12-23, untested on a console)

**The Pro's hangs: the package's NEO flag (strongly supported, not confirmed yet).** param.sfo's ATTRIBUTE was
0x800002: a Pro gave the app its own GPU (4 shader engines, 36 CUs), while the winsys describes and programs a base
PS4's (2 engines, 18 CUs, GB_ADDR_CONFIG 0x00011003). Sony's Pro start-up sequences write registers (0xEB/0xEC, 0x258)
that RADV never does.
- Every GPU hang in our logs since v00.93 is on the Pro in that mode (USM on DXVK and WineD3D, PROClient). The older
  ones (v00.88, v00.90, v00.91) were on the base PS4: DRAW_INDIRECT_MULTI, fixed in v00.93.
- GTA IV: 128,036 submissions without a hang on the base PS4 (v01.12b); #42 and #45 are the same game hanging on a Pro.
- Now 0x2: a Pro runs WinePS4 as a base PS4. Cost: 640 MiB less direct memory (5248, not 5888, was expected; v01.56 in base mode still reported 5888), and the 2.13 GHz CPU only
  with the PS4's own Boost Mode. `WINEPS4_NEO=1 app/package.sh`: with the flag, for a comparison.
- `**** Base Mode ****` in wine.log names the Gnm module that was loaded. It doesn't say which mode the app is in; the new
  "wineps4: console:" line does.
- Not explained by it: #54 (base PS4, UE5, hangs at ~5,800 submissions). (Draws with a count buffer, below, can't be it:
  Direct3D 11 has none and DXVK records none for it, v01.53.)

**Why a hang took the console with it.** The PS4's interface draws with the same GPU. klog: "GPU failed to become idle
within 500 ms", "Hp3d time out", "Killing Shell UI since HP3D has timed out". The hung program lived on (USM.exe never
exited on v01.51), so nothing got the GPU back; when the system ended the app itself (v00.91), the next GPU open logged
"reinitilize primary rings" and the console went on.
- mesa-ps4-hang.patch, ps4_hang_thread: the GPU at the same submission for 20 turns of 100 ms (2 s, as Windows' TDR): the
  report, then ac_ps4_gpu_hung (port/ps4_wine_port.c) ends the program with 0x887A0006 and the desktop says so.
  RADV_PS4_HANG_END: seconds, 0 off. Counted in turns: rest mode isn't a hang. That this is enough for the PS4 to get
  its GPU back is NOT tested.
- The desktop stood too: its main loop called sceImeUpdate, which never returned once the interface was gone. libSceIme's
  calls are on a thread of their own now (shell/hwkeyboard.cpp, ime_do), 250 ms at most. Its mutex and condition variables
  are never destroyed: a destructor waits for the worker at exit (tests/ime-worker.py found that).

**Draws with a count buffer** (Direct3D 12's ExecuteIndirect, OpenGL's indirect count). The PS4's 0x2C/0x38 are an older,
shorter packet than Mesa's (6 dwords, no count address), which is why Mesa's hung it in v00.91. Sony's
sceGnmDraw(Index)IndirectCountMulti have opcodes of their own, 0x9C and 0x9D, with Mesa's 9 dwords (read in shadPS4's
gnmdriver.cpp and pm4_opcodes.h). Used now; RADV_PS4_DRAW_COUNT=0 doesn't offer them. Not tested on a console.

**Performance.** PA_SC_RASTER_CONFIG was Bonaire's 0x16000012: PKR_MAP 0 reaches 4 of the PS4's 8 render backends. Now
0x2a00161a, as fail0verflow's PS4 Linux patches and the forks after them have it (tests/gpu-hang.py decodes both).
RADV_PS4_RASTER=0: the old one. The gain isn't measured. ps4-kit's other ports likely have the same value: not checked.

**Games that don't run**
- NFS Most Wanted 2012 (#43): found. A 32-bit program's CONTEXT with reserved MXCSR bits was copied into the syscall frame
  and the dispatcher's xrstor faulted (rip 0x6003004A in v01.31), then in a loop on the kernel stack. Masked in both
  context setters, and such a loop ends the process. Whether the game then runs is unknown.
- Windows components stuck at "installing" (#59): cause not found. The page waited for an exit that never came. It now
  takes result.txt or the process's absence as the end, shows the time, and Cross twice stops it.
- Terraria (#52): not determined. Faults inside a Unix call are an ERR in every wine.log now: ask for one from v01.52.
- Unity's second Direct3D 11 device (#50, maybe #47) and small full-screen frames (#49): fixed in v01.46 and v01.51, no
  retest from the reporters yet.
- #35, #37, #48, #51, #56, #57, #58: the attached logs don't say.
- Latent: ps4-kit/gpu/ps4_vk_wsi.cpp's g_instance is the newest VkInstance and isn't cleared when that one is destroyed.

## v01.53: memory for Unreal Engine 5, floating-point state in signals, launch options (2026-12-25, untested on a console)

Found while working out what Granny Remake (UE 5.6, Direct3D 11 through DXVK) needs. On a PC, with host Wine, DXVK and a
software Vulkan driver, it runs from its menu into the game with this setup; its need is close to what the PS4 has.

- **The mcontext's floating-point state is at +0x100, not +0xE0** (port/include/ps4_wine_compat.h; the kernel's
  get_mcontext and sendsig, the same from 5.05 to 14.04). Up to v01.52 every CONTEXT Wine made in a signal handler had
  its FP state read 32 bytes too early (MXCSR 0, or after a page fault the low half of its address; XMM registers shifted by two), and one written back went there too.
  Exceptions and SuspendThread/GetThreadContext are affected; which games it broke isn't known.
- **Freed memory goes back while a program runs** (port/ps4_wine_vm.c). Freed pages stayed the program's until it ended, so
  a loading peak was lost to the GPU's buffers, which come from the same pool. Over 128 MiB of them, all but half of that
  goes back; when the GPU driver finds no memory, it asks (ac_ps4_reclaim_memory, mesa-ps4-reclaim.patch, ps4-kit's Mesa
  patch 0037) and gets all but 16 MiB. What a program gave back it may take again without leaving the app
  WINEPS4_DIRECT_RESERVE_MB. Chunks go down to 4 MiB when no 64 MiB run is left. WINEPS4_VM_TRIM_MB: the 128, 0 off
  (Diagnostics > Freed memory goes back). tests/vm-trim.c.
- **WINEPS4_THREAD_STACK_KB** (ntdll thread.c): the stack of a thread made without a size, in place of the program's. The
  game's 24 such threads at 2 MiB, not 11.5: about 230 MiB less. Off by default.
- **map_view reserves first and backs what is kept**: the alignment's slack was backed and cleared, then freed.
- **Launch options** ([args] in a game's profile, its Game settings page), and the Library finds an Unreal Engine game's
  program in <Project>/Binaries/Win64.
- #54's hang: geometry shaders are the next suspect (UE5 draws with them in its first frames; no other game of ours is
  known to). r.PostProcessing.PreferCompute=1, r.TranslucentLightingVolume=0 and r.AllowPointLightCubemapShadows=0 in
  Engine.ini leave none in this game's menu and first room, for a comparison on a console.

## v01.54: threads that never got a core, a shader register limit, reading ahead (2026-12-25, untested on a console)

Three runs of Granny Remake on the Pro (as a base PS4) with v01.53:
- Runs 1 and 2 ended in a GPU hang at the intro scene's first frame. The second, traced (RADV_PS4_TRACE=1), stopped at
  one dispatch: the column pass of Unreal's FFT bloom, 1x1x514 groups, 256 VGPRs. The passes of the same kind before it,
  with 128, finished. r.BloomQuality=0 leaves them all out; run 3 with it had no hang.
- Run 3 played at 30 frames a second, then stopped for good in a load, 146 s after the start: 93-96% of the 7 cores in
  use, no frame, and nine of the game's threads ready with no core.

- **A starvation guard in every program** (port/ps4_main.c program_guard, ps4-kit's ps4_kit_start_guard). The PS4 gives
  the cores to the highest priorities alone. The desktop's guard was to raise the programs' starved threads too, but the
  kernel's rtprio_thread finds only threads of the caller's own process (read in six kernels, 5.05 to 14.04): it never
  raised one. Now each program has its own: a thread that got under 5% of a core for a quarter second runs at the normal
  700 until it has slept (2 s at most), and if that isn't enough at 645 for a quarter second, three threads at a time.
  Seven of the nine are most likely DXVK's shader compilers (lowest priority, 720). That the busy threads waited for them
  is inferred, not proven. Settings > Diagnostics > Starvation guard. Its lines: "[guard <program>]".
- ntdll: a thread's own priority is told to the guard; thread names go to the kernel (the guard's lines and the thread
  profile show them); a sleep doesn't yield first (with all cores busy the yield outlasted a Sleep(1), which then never
  slept, and lower priorities got nothing); the futex queues' spin lock sleeps after 1024 tries. WINEPS4_LOW_PRIORITY=normal
  (a game's [env], a test): threads below normal always run at 700.
- **At most 220 VGPRs a shader** (mesa-ps4-vgprs.patch; RADV_PS4_MAX_VGPRS, 256: as before), and a shader with one wave a
  SIMD gets what it needs and 8 more: the FFT pass takes 140, with no scratch. 220 is the most any shader in the PS4's
  system software has. Why 256 hangs isn't known (the kernel reserves no VGPRs), and that this cures it isn't proven. 278
  of the game's 280 shaders are unchanged. Every shader is compiled again once after this update.
- **Reading ahead** (WINEPS4_READ_AHEAD=<MiB>, off by default; Diagnostics > Read big files ahead, also on a game's page):
  the reads of files over 16 MiB are kept in <prefix>/readahead/<program>.txt and done ahead, while the disk stands idle,
  the next time. On a PC with a disk model of 75 MB/s and 12 ms: the start about 2 s shorter, a level's reads 2.6 s in
  place of 5.4, 30% more read in all. Bigger requests and parallel reads made it slower or no better.
- The GPU driver's log lines go to the kernel's log only with RADV_PS4_KLOG=1: they took about 10 ms each, 1 s of a start.

## v01.55: a race in Wine's WaitOnAddress (2026-12-25, untested on a console)

- **RtlWakeAddressAll and RtlWakeAddressSingle took a waiting thread's address before they took it out of the queue**
  (dlls/ntdll/sync.c, the same in Wine 11.0). A thread whose wait had just timed out sees no address and returns without
  the lock, and its entry is on its stack: a waker that lost its core between the two steps then unlinks whatever the
  stack holds by then. Condition variables, SRW locks and WaitOnAddress all go through it, and Unreal waits with timeouts
  everywhere. The address goes last now. Host test with the source's own code: with a pause between the two steps the
  old order broke the list in 3 of 3 runs, the new one in none of 3; without a pause neither did in a million
  operations. The PS4 can keep a thread from its cores for seconds, a PC hardly ever does. Whether Granny Remake's
  freeze was this isn't known: threads that spin in a broken list would look like it.

## v01.56: frame pacing, who has the controller, the quick menu (2026-12-25, untested on a console)

v01.55 on the console (Pro .137, base mode, Granny Remake, about 9 minutes, two starts): no freeze, and the starvation
guard never had to raise a thread, so which of v01.54's and v01.55's changes ended the freeze isn't known.

**Frames**
- Granny Remake's 30 frames a second were our own settings' cap, in three places (rhi.SyncInterval=2, FrameRateLimit=30,
  dxgi.maxFrameRate=30). Behind the cap the GPU was near its limit too.
- **Frames overlap** (WINEPS4_FRAMES_OVERLAP=0 off): the submit thread waited for the GPU and copied 8 MiB before the
  next frame's work could reach the GPU. A frame thread does both now (ps4-kit, ps4_vk_wsi: set_window_frames); a present
  waits only until the frame before it was handed over.
- VSync paces: nothing waited for a refresh of the screen before, only frame limiters did. The desktop counts the frames
  it has shown (ps4_display.h) and a FIFO swapchain waits for that, 50 ms at most (the desktop may show something else).
- The desktop's 8 ms sleep ends when a full-screen frame arrives (not under the Library).
- wine.log's flips line, every 10 s: "GPU busy x ms a frame, y% of the time; frames under 25 ms: a, under 42 ms: b,
  longer: c".
- A game started full-screen over an open Files window never took the quick path: every frame was a whole scene
  (quick_frame_allowed looked at desktop_on_top only).
- PC test (the real files, a made-up GPU and a 59.94 Hz screen): up to 16 ms of GPU time a frame, each frame is shown once,
  one refresh apart; 18, 20 and 25 ms give 56, 50 and 40 a second (53, 48 and 39 before). When the GPU is fast, a frame
  takes 67-75 ms to the screen, 34-54 before (the old way dropped frames instead).

**Who has the controller**
- **A change of owner gives nobody a button that was held for it** (shell/padowner.h: PadHeldBack, HeldBack). With
  L1+L2+R1+R2, 432 of the 576 orders of pressing and letting go left a stray press: the buttons still held went to the
  game as LB, RB, LT and RT, or to the desktop as a click or a change of window. The owner before now gets them let go,
  the one after nothing until all of that controller's are let go. The same for the quick menu, the close buttons, a game
  that ends, and each controller by itself.
- As the desktop's buttons the four shoulders count 0.1 s late (LateButtons): R2, pressed a frame before the others of
  the four, clicked. A shorter tap counts when it is let go. A game gets them at once, as before.
- The quick menu keeps the input while it is open: the touch pad's movement went to the game under it. A mouse button
  held in a program is let go when the menu or the PS4's keyboard opens, and the sticks too. A left stick still pushed
  when the menu opened stepped down to Restart WinePS4: it steps after it was let go once.
- A program given the controller isn't told keys and mouse in its first 3 s (20 s if it opened a controller in an earlier
  run: desktop.ini, controller_opened). The first run after the update knows of none: a game that opens its controller
  more than 3 s after its window has keys and the mouse until then, that once.
- A controller that doesn't answer (scePadReadState fails, or it isn't connected) stays connected for programs with
  nothing pressed for 5 s; it was taken from Windows at once and made again. A button held all through isn't a second click
  of the desktop. (Why it happened on the console isn't known: v01.55's log has only Windows' lines for a new controller.)
- A game's window made again within half a second keeps the controller. A Files window under a full-screen game no longer
  counts as the one in front.
- **Touch pad moves a game's pointer** (Settings, WINEPS4_PAD_TOUCH=0 off): while the game has the controller and shows a
  pointer, a finger drawn across the touch pad moves it and Cross clicks; any other button or a stick, or 6 s, ends it.
- **Controller log** (Settings, WINEPS4_PAD_LOG=0 off): "shell: controllers: ..." for each change of owner, its reason.
- Host test: tests/padowner.cpp (its build line is at its top).

**The quick menu and the frame counter**
- The quick menu is a sheet at the right with the game's cover and name, a row for each choice without explanations, and
  the state (Game/Pointer, On/Off) at the right. What asks twice turns red.
- The frame counter is the desktop's own (desktop.ini, frame_counter and frame_counter_corner): the frames the program in
  front presents, also those the desktop never drew (the driver's messages say how many were dropped), the time of one,
  and the GPU's time. Settings' global DXVK_HUD switch is gone; an env.txt with DXVK_HUD=fps turns the counter on instead.

## v01.57: freezes, memory, engines, low resolutions, newer Wine fixes, shared speed (2026-12-25, untested on a console)

Everything here was built and tested on a PC only. Each part was made by one and checked by another; the parts:

### Logs of the reported issues, read again (v00.71 to v01.52)

- **A program was refused memory with 347 MiB free** (#36, Dispatch without DXVK; any large game can meet it): a new
  overflow heap needed one free run that held it and the 256 MiB reserve, and the largest run was 136 MiB. malloc returned
  NULL in the shader compiler. The reserve is counted over all of the free memory now, and before an allocation fails a heap
  of 16 MiB may take it down to 128 (ps4-kit: overflow_direct_last; runtime/ps4_overflow_plan.h). A refusal is asked again
  after 2 s. tests/heap in ps4-kit: with the log's figures none before, 208 MiB in ten heaps now (up to 16 heaps a program, 8 before). The same game's freeze in
  a cutscene isn't explained by it.
- #43: most likely WinePS4's own signal context fault, mended in v01.52 and v01.53 (page faults: the low half of the fault's
  address was taken for MXCSR). #50's first part (Schedule I): probably v01.46. #9: v00.72.
- #40 and #50's second part (Unity, base PS4, not a Pro): the GPU stood still at the first map. v01.46, v01.48, v01.52 and
  v01.54 changed what may matter; needs gpu-hang.txt of a new version with GPU hang trace on.
- #12: the main thread turns in the game's own code; #37: the game gives RtlInitializeCriticalSectionEx the address 0x2C;
  #51: perhaps v01.53's floating-point state. #10, #15, #33: the threads stand in the kernel's wait for a free page.
- Can't be told from their logs: #28, #35, #47, #48, #54, #57, #58.

### Freezes

**Freezes: what could leave a thread or every program standing** (found by reading; each has a host test that fails on
v01.56's source and passes now; which of them players' freezes were isn't known)
- **The fast waits' lock could stay held by a dead process.** Who holds it was in two fields: a process killed between
  the two writes (a game closed in the Task Manager, a crash, the memory guard) left a lock without a known holder, and
  wineserver, the desktop's Windows side and every program waited for good. The holder's process is in the lock word itself
  now; the next one that waits for it 0.5 s asks the kernel whether that process lives, takes the lock over and makes the
  list of waiting threads again from its blocks (ps4_fastsync.h: ps4fs_repair). The kernel also says "no such process" of
  one in another jail, so only a process that sees the desktop's believes it; the others leave the lock to wineserver,
  which asks for it as the dead one's threads go. tests/fastsync.c: 1500 processes killed in the middle of their work,
  25 to 50 of them with the lock: v01.56's list of waits came out wrong. An object the dead one was just handing over
  (a few instructions) can still be lost.
- **A dying thread's wait block** was given back twice (the second time under its next owner, whose wait and all behind it
  fell out of the list) or never (its wait had just been met; at 2048 lost ones no thread could wait). Blocks have a serial.
- A wait that has slept for a second looks whether it is still in the list and whether what it waits for is there.
  wine.log: "had missed a wake-up, and goes on": **such a line means a fault still to be found**.
- **Direct thread alerts** (WINEPS4_ALERT_FUTEX=0 off): what critical sections, SRW locks, condition variables and
  WaitOnAddress sleep on was an event with a handle in the program's own table. A program that closes a handle of its own
  twice (Windows only says no) could close it, and that thread never woke again. It is a word of memory and the kernel's
  _umtx_op now (WAIT_UINT and WAKE, the ones the fast waits use). Each process asks the kernel once whether it takes that
  memory's words; if not, events as before, and wine.log: "thread alerts: the kernel refuses to wait on their memory". Two
  threads waking each other on the PC: four times the rate. tests/alert.c.
- **Freed memory stays reserved** (WINEPS4_VM_REPLACE=0 off): memory a program gave back (MEM_DECOMMIT) or laid a shared
  file over was unmapped, then reserved again. In between, a mapping the kernel places by itself on another thread (the
  heap, a stack, the GPU driver's memory) could land there and was then taken away under its owner: a crash somewhere else,
  later. It is replaced in one call now. Each process tests at its start that the PS4 does that; if not, wine.log says "a
  reservation does not take the place of mapped memory" and all is as before. tests/vm-hole.c.
- **Threads stopped outside the heap** (WINEPS4_HOLD_SIGNALS=0 off): a thread ended by TerminateThread or the program's exit,
  or suspended by a garbage collector (Mono, .NET), inside the Unix side's malloc or stdio kept the lock of the whole
  process: a program that stays after its window closed, a collector that never comes back. ps4-kit keeps such a signal
  until the thread leaves (ps4_hold_signal, tests/signals). pthread_exit may unwind the stack through the place the signal
  is sent from, so those destructors are noexcept(false): without it the whole program ended there. Other locks of the
  Unix side (the GPU driver's, wineps4.drv's socket) are not covered.
- **Files put away** (more than PARK_HIGH open): LockFile looked at the closed descriptor first. A shared lock was refused
  (STATUS_ACCESS_DENIED: SQLite's reads, some saves), an exclusive one became a shared one. server/fd.c, set_unix_lock.
  (Checked with the function by itself; no test in the repository.)

**The controller "stops working" in GTA IV after 10-20 minutes and only moves the pointer** (#30, #32): L1+L2+R1+R2 for half
a second takes the controller from a game, and is remembered; in a car they are shooting, brake, handbrake and gas. Taking
it back needs a whole second with both sticks let go now (padowner.h: PadChord); giving it is half a second as before. A
game that lost it that way before the update: hold the four, or the quick menu, once. (Likely, not proven: no log.)

Read and found in order: the server's event loop and message queues, thread start and exit, the timeouts, the audio mixer,
the 32-bit fast path. Issues #12, #33, #36, #40, #50 (its second part) and #51 are from v00.71 to v01.31 and their logs
don't show which fault they had: they need a run of this version.

- **Merged by hand**: the fast waits' table is asked for with class 0x5035 and the timer below with 0x5036. ntdll's Unix
  side had the old numbers written out: 32-bit programs would have lost their fast waits without a word, or read the timer
  as their table. It uses the header's names now, so two equal ones don't compile.

### Engines, low resolutions, installers

**Game engines** (untested on a console)
- **Unreal Engine 4 and 5 and Unity games are recognized** (port/ps4_engine.c) from the program and its folder: a few reads
  of at most 64 KB, nothing kept, asked again by whoever needs it. Unreal: <Project>/Binaries/Win64 with
  <Project>/Content and Engine beside it, the version from the program, its crash reporter, the prerequisites' installer or
  the archives' .utoc. The engine's launcher names the game's program in its resource 201. Unity: <name>_Data, the version
  and the list of graphics in globalgamemanagers.
- What they get, where neither the game's settings, its command line nor env.txt says something:
  - Unreal 4, 5: `-d3d11`, WINEPS4_THREAD_STACK_KB=2048 (when the program's own reserve is larger). Unreal 5 also
    `-corelimit=5`. No -d3d11 when VKD3D-Proton is chosen, for the game or for every program, or its settings name another
    renderer; no -corelimit when a number of cores is chosen, for either.
  - Unity: `-force-d3d11` only when its list has Direct3D 11 and another first.
  - Not defaults, on purpose: DXVK's memory limits (RADV here already says 2048 and 1024 MiB), reading ahead (256 MiB),
    anything that changes the picture.
  - Measured (Granny Remake 5.6.1): the stacks, 230 MiB less. **Not measured: -corelimit=5's own gain**; the console runs
    had it only together with other options. If an Unreal 5 game got slower, try the switch first.
- Unreal 5 refuses -d3d11 when the game's settings list no Direct3D 11 shaders. The line that allows it goes to the user's
  own UserEngine.ini (AppData/Local/Unreal Engine/Engine/Config), which every Unreal game reads and none writes; no game's
  file is touched, and one the user has already is left alone (without the line in it: no -d3d11 either).
- The options are added by the desktop (launch) and, for a game Steam or a launcher starts, in ntdll's NtCreateUserProcess;
  never twice. The stack size is set as the game's process begins (program_engine).
- **Off**: WINEPS4_ENGINE_DEFAULTS=0, Settings > Diagnostics > Settings for known game engines; for one game, the first
  heading of its settings page, which also says what the game gets. wine.log names the engine of every game that starts.
- PC: Granny Remake with nothing exits, with -d3d11 alone stops in WindowsDynamicRHI.cpp:899, with what this adds comes to
  its first screen on Direct3D 11 (one run; two earlier ones had no X display to draw on). tests/engine.c: made-up folders,
  settings, damaged files.
- **Unreal's launcher and the Visual C++ runtime** (#54's 9001): it wants 14.42.34438 or later (5.6), both in the registry
  and in the versions of msvcp140_2.dll and vcruntime140_1.dll; Wine 11.0 says 14.42.34433. Now 14.51.36247, as upstream. A
  prefix keeps its old keys, so ps4_main.c rewrites them at the start, only where all three values are still Wine's.
  - **Side effect**: Microsoft's own 2015-2022 setup, run by a game (tried: 14.44.35211), no longer replaces Wine's
    msvcp140, msvcp140_2 and vcruntime140_1, which now say they are newer; vcruntime140, concrt140 and mfc140 still become
    Microsoft's. Setups older than 14.42 left that mix before too. A program that needs all of Microsoft's: Windows
    components > Visual C++ 2015-2022, which takes them out of the packages itself (vcruntime140_1 with them now).
- C:\users\Public and its Documents, Desktop, ... are made like the user's own folders (the package's prefix has no users).
- ps4-kit: with several VkInstances, the newest one destroyed left ps4_vk_wsi asking RADV through freed memory at the next
  vkCreateDevice (a host test with the address sanitizer: use after free before, ok now). Not seen on a console; found
  reading the code for #52.

**A game in a lower display mode was a small picture at the top left (#49)** (untested on a console). v01.51 mended only a
small frame in a window that covers the screen in the screen's own mode. The other way: a game that sets 800x600
(ChangeDisplaySettings, Direct3D full screen). The driver has one mode; win32u offers 15 sizes from 640x480 to 1920x1080 and
goes on in the mode's coordinates, with the window's place on the screen worked out (800x600: 1440x1080 at 240, 0) and all of
the screen as its visible rect. The driver sent a Vulkan or OpenGL frame in the mode's coordinates (800x600 at 0, 0), and
win32u's scaled GDI picture at 0 instead of 240.
- dlls/wineps4.drv/window.c keeps each top-level window's rects on the screen; GDI's pixels go to the middle, without the
  padding win32u keeps past the window. vulkan.c frame_message/scaled_message: the frame's place on the screen; scale_frame:
  made larger there (each point a mix of the four around it, SSSE3), straight into the shared slot, black at the sides. The
  desktop gets an ordinary 1920x1080 frame, so the direct path and the VSync pacing work with it. The protocol and the
  desktop's drawing are as they were.
- A small frame for a full-screen window in the screen's own mode (v01.51's PS4_PIXELS_FIT) takes this way too: softer than
  the desktop's nearest points. So does a program Wine scales because it doesn't know of the DPI.
- Cost for each such frame, on the present's or the frame thread: on a PC 0.8 ms (800x600) to 1.2 ms (1600x900), five times
  a plain copy. Perhaps 8 to 13 ms for 1280x720 on the PS4 (reckoned, **not measured**): the first thing to look at if such
  a game got slower.
- **Off**: Settings > Diagnostics > Low resolutions fill the screen (WINEPS4_SCREEN_SCALE=0: as before), also per game.
- PC: tests/display-modes.c with tests/display-desk.py (a driver built for the PC, a stand-in for the desktop), old driver
  against new: 640x480, 800x600, 1280x720 and 1280x1024 fill the screen; ordinary windows, child windows, programs that know
  the DPI, a mode set back, and everything with the switch off give the same picture, point for point. tests/scale-frame.py
  <wine>/dlls/wineps4.drv/vulkan.c: against floating point, with the sanitizers. Not tried: DXVK (the same function takes its
  frames), the pointer in such a game (by the code the server turns the screen's coordinates into the mode's).

**Windows Installer waited for ever for a helper that wasn't there** (dlls/msi/custom.c; Wine's own fault, not a fix from
upstream). A setup's custom actions run in `msiexec -Embedding`. msi.dll didn't look whether that process started, and
ConnectNamedPipe waits without end for one that ended before it opened the pipe. On the PS4 a start can fail (no memory
outside the 7, no free process). Now the setup fails with 1603. PC, Visual C++ 2005 with a syswow64\msiexec.exe that ends at
once: before, still waiting when stopped after 60 s; now 1603 within seconds; with the right msiexec.exe it installs. In the
catalog only vcrun2005 starts that helper, so this is NOT shown to be #59's cause ("every component").
- tricks.exe: after 30 s, 1 min, 2 min... of one setup the running processes and visible windows go to tricks.log; a setup is
  in a job and ends with tricks.exe (Stop left msiexec.exe running) or after the 30 minutes.
- The page: a tricks.exe that never got to its first step within a minute (it is ended then), or that Stop didn't end, counts
  as ended.
- New: Visual C++ 2010 (DLLs only), from the same two downloads.
- The VC 2015-2022 bundle run by itself (as a game's own setup does) installs on the PC, both bitnesses, so its failure on a
  console (#44, #46) isn't in Wine's common code.

**What the other reports say**
- NFS Carbon, Underground 2, Most Wanted (#35, #37; v01.31): ntdll+0x51eb8 is RtlInitializeCriticalSectionEx writing
  DebugInfo, called with the address 0x2C: probably a structure of the game's file system that was never allocated. v01.31
  told programs of 636 MiB of memory (until v01.36): a possible reason, not a proven one.
- #29, #34 (signal 11 at 0xfffff, Pro; v01.65: it is Wine's virtual_init with no memory for its tables, see there): the address fits none of the ELFs kept (v01.31, v01.47 on). Pros run in base mode
  since v01.52.
- #9: fixed in v00.72 (TEMP pointed at a folder the console lacks). #11: Settings > System > Remove WinePS4's files, v00.72.
- .NET Framework 4.8 (#55): not offered. Its setup sees Wine Mono's NDP\v4\Full key (Release 533320, newer than 4.8's
  528049). It needs Mono's keys away, .NET 4.0 first, Windows 7 as the version and mscoree native, and changes the one prefix
  all programs share. A separate prefix would come first.
- #48, #56, #57: nothing in the code points at a cause; they need a log.

### What every game uses, cheaper

Measured on a PC with host builds of the port's own code (the driver, ntdll, shell/winwindows.cpp, FFmpeg's media build),
and with run 3's and run 4's thread profiles. The numbers are the PC's.

- **DXVK's frame rate limiter busy-waited** (WINEPS4_LIMITER_SLEEP=0: as before; Settings > Frame limit sleeps).
  dxvk-queue's 28% of a core in run 4 with 70% of its time in select: the select is NtDelayExecution's and does block. The
  CPU went after it: DXVK's util_sleep.cpp takes four timer periods (our NtQueryTimerResolution says 1 ms) and a sixth of the
  frame off the sleep and reads the clock in a loop for that long: 9.5 of 33.3 ms, 28.5%. It means not to do so on Wine.
  NtQueryTimerResolution now fails when a file named d3d8, d3d9, d3d10core, d3d11 or dxgi.dll calls it (the call's return
  address, its mapped file's name); everyone else gets the answer as before. tests/pace.c with DXVK 3.1.1 (the cap set with
  DXVK_CONFIG: this version doesn't read DXVK_FRAME_RATE), share of a core:

  | cap | before | now | the frames |
  |---|---|---|---|
  | 30 (D3D11) | 28.4-28.8% | under 1% | 30.000 a second both ways, deviation 0.02-0.12 ms before, 0.04-0.12 now |
  | 60 (D3D11, D3D9) | 40.2-40.6% | under 1% | 60.000 a second both ways, deviation 0.02-0.30 ms before, 0.07-0.37 now |
  | 30, 60 (32-bit D3D9, D3D11) | 28.5%, 40.5% | under 1% | 30.000, 60.000 a second both ways |

  The limiter counts from a fixed grid, so a late wake doesn't add up. How late the PS4's select wakes isn't measured; run 4's
  28% itself says that it is well under a frame (a sleep that ends late leaves less to busy-wait), and the thread stood ready
  without a core for 0-2% of the time there. wine.log says
  "d3d11.dll sleeps until a frame is due with no busy wait" when it acts.
- **A 64-bit program's QueryPerformanceCounter** without crossing (WINEPS4_FAST_QPC=0: off, the switch that 32-bit programs
  have had since v01.17). Granny Remake (Unreal Engine 4) reads it 51,000-58,000 times a second. 88 ns a call before, 10 ns
  now; the game's crossings 225,000 a second before, 164,000 now (what is left is mostly SwitchToThread). tests/qpc.c: never
  goes back, in a thread or between threads, and stays inside NtQueryPerformanceCounter's readings around it. The line is
  the closest of eight readings now, for 32-bit programs too: one reading could be cut in two by a switch of threads.
- **GDI's pictures through shared memory** (WINEPS4_GDI_SHM=0: the socket; Settings > GDI pictures in shared memory). What a
  program draws with GDI, or with DirectDraw or SDL where they end in GDI, went into the desktop's socket a row at a time
  (1080 writes for a screen) and the program waited until the desktop had read it. Changes of 128 x 128 pixels or more take
  the two slots Vulkan's frames have had since v01.10; never dropped: with both slots unread for 20 ms, or with a presented
  frame under way, the socket. Smaller ones go in one write. tests/gdi.c, whole pictures:

  | size | pictures a second | the program's time for one | the desktop's |
  |---|---|---|---|
  | 1920x1080 | 187 -> 490 | 5.3 -> 2.0 ms | 4.8 -> 1.2 ms |
  | 1280x720 | 382 -> 1255 | 2.6 -> 0.8 ms | 2.4 -> 0.5 ms |
  | 640x480 | 1463 -> 6116 | 0.7 -> 0.2 ms | 0.7 -> 0.1 ms |

  The desktop's picture of each window is the same bit for bit with the switch on and off: after 2000 changes of all sizes, in
  40 windows made one after the other with the memory made anew five times on the way, and from five threads at once, 64- and
  32-bit, also with a desktop that stands still for 60 or 150 ms at a time (tests/gdi.c mix, grow, threads). For that:
  - the driver leaves the memory's name to the desktop once it told it the number: it dropped it when it made larger memory,
    and the desktop may not have opened the old one yet;
  - GDI's first picture in each memory is waited for (half a second at most). A desktop that couldn't open the memory left the
    window black: that picture and all later ones go by the socket then, and wine.log says so.

  Each program that draws this way takes two slots of its window's size, 18 MiB for a full screen. A full-screen GDI window
  isn't shown straight from them: Wine's surface for it is 1152 rows high. The desktop counts GDI's pixels as changes, not as
  frames (tests/display.cpp). The gain on the PS4 should be larger: a Unix socket holds 8 KiB on
  FreeBSD unless told otherwise, about one row. Whether this is Streets of Rage Remake's lag (#39) isn't known: no log of it.
- **Videos (Media Foundation)**. The thread pool thread with 28-31% of a core in runs 3 and 4 is the game's movies (winegstreamer.so
  is loaded just before it starts). Two of its costs are gone:
  - mfplat keeps the memory of the last four media buffers of 512 KiB to 8 MiB until MFShutdown. Each picture took one or two
    from the kernel and gave them back: a fault for every page. A 1080p picture's buffer made, filled and freed: 1.3 ms before,
    0.3 now. They are cleared as before. 32 MiB at most are kept.
  - winegstreamer writes a decoded picture straight into its reader's buffer, not by way of its own.
  - tests/videobench.c: 1.1-1.5 ms of CPU a 720p picture besides decoding before, 0.5-0.6 now; 1.2-2.7 and 0.5-0.8 for 1080p.
    The pictures are the same bit for bit in 64- and 32-bit programs, for five videos from 322x242 to 1920x1080, and
    tests/mediatest.c passes in both. In the game's menu on the PC: these threads 27% of a core before, 10.5% now.
  - WINEPS4_MEDIA_DIRECT=0 (Settings > Videos' pictures copied less): both off.
- **swscale writes past the end of a picture** (fixed): 16 to 64 pixels at a time, so up to 32 bytes past the last row when the
  width is no multiple. The stream's own buffer had room for that, the reader's has none: the first try at the change above
  ended a 322x242 video's program. The decoder transforms (H.264, WMV) have written into their caller's buffer directly since
  v01.24, so there it was a fault already: an 854 wide video could damage the program's heap. A flipped picture (RGB32, bottom
  row first) of such a width also had the starts of its rows overwritten. Widths that are multiples of 64 (1920, 1280, 640) go
  straight, all others by way of a buffer of ours. tests/pictures.c tries 130,760 pictures of all widths and formats.
- Tried and left out: our own SSE2 loop for I420 to YUY2 (no faster than swscale's); calloc instead of malloc and memset in
  mfplat (nothing: the faults cost, not the clearing).
- Looked at, nothing to gain: audio (FAudio's and the audio client's threads about 1.5% of a core each), Mesa's wait for the
  GPU (64 looks, then asleep). SwitchToThread, 100,000-200,000 a second in Granny Remake, is the game's own waiting: a
  cheaper one would only turn faster.

### Fixes from newer Wine

Wine 11.1 to 11.23 were read for fixes that end crashes, deadlocks, races, leaks, missing functions or wrong results in
what games, engines and installers use. 89 commits on the Wine tree, one per fix or small group; 82 name the upstream
commit they come from ("From Wine: ..."), and each can be reverted alone if a game gets worse. Proton 11.0 has
nothing newer than what v01.26 took. No setting was added: none of them trades one game for another.

**A controller lost for good (our own find; Wine 11.23 has both faults)**
- A controller taken away and made again within a fraction of a second could stay gone for games until WinePS4 was
  started again. v01.55 did that whenever a controller didn't answer once (see v01.56), and the bus still does
  it when its connection to the desktop drops.
- hidclass, winexinput: a device removed before the PnP manager asked for its children left them behind. Their names are
  made of addresses, and refused the next device at the same address ("Failed to create child PDO, status 0xc0000035").
  The parent deletes children it never reported; ntoskrnl forgets a deleted device it still had to ask.
- winebus took a removed device out of its list twice, the second time with old neighbours: a device added in between
  fell out of the list.
- PC test (the real bus_ps4.c on a made-up desktop, 30 quick goes and comes): the controller was lost in 28 of 30 runs
  before, in none of 38 after; checked again with other timings: 16 of 16 before, none of 16 after. A possible cause of "the controller stops after 10-20 minutes" (issues 30 and 32), if
  wine.log has that line; not proven.
- xinput1_3: state is read without the controller's lock, a slot can't be lost or doubled when controllers come and go,
  and an empty slot looks for a new controller twice a second at most.

**What else changed, by part**
- ntdll, kernelbase, kernel32: RtlBarrier with a wrapped count, an endless wait at exit with a thread pool, vectored
  handlers with Windows' own structure (anti-tamper code walks it), a critical section whose semaphore was closed, a
  folder can be renamed while FindFirstFile is open on it, quoted command lines, StrCmpN past the end,
  SetThreadpoolTimerEx, Pss* stubs (crash reporters).
- C++ runtimes: scanf sets with characters above 127, streams without a buffer, rethrow_exception, __ExceptionPtrSwap,
  _Xregex_error, msvcp60's wide strings. msvcrt's time() took 1.7 us and takes 0.07 (32-bit 2.1 and 0.26).
- wineserver, win32u, user32: windows left in lists, atoms and GDI handles leaked. **Each change of a window's icon
  leaked GDI handles** on the PS4 (it uses win32u's own null driver there): the test's 40,000 changes ended the program.
  GetRawInputDeviceInfo asked mountmgr for every device again when it didn't know one: 3 ms a call, now under 0.1.
- **d3dx11_42/43: D3DX11CreateTextureFromFile/Memory/Resource, CreateShaderResourceViewFrom..., GetImageInfoFrom...**
  A program that called one of the missing ones ended ("unimplemented function"). The four view functions from files and
  resources aren't in Wine yet either.
- Media: the last pictures of a video come out, a read after a seek waits for it, a failed ReadSample calls back, the
  media engine loops and keeps the last picture; leaks in winegstreamer, qasf,
  evr; amstream's flush no longer hangs. faudio: a wrong bitrate in an xWMA header.
- dinput (a deadlock in DllMain, action maps), windows.gaming.input (every controller is found), d3dx9 (double frees in
  effects and meshes), mmdevapi, winmm, dsound (denormals), opengl32 without a context.
- Installers and the web: msi (overflows, missing manifests, failed cabinets, exceptions in custom actions), wusa, winhttp
  (64 KB of headers, an overflow, WINHTTP_OPTION_DECOMPRESSION), wininet, crypt32 (signatures with attributes in
  another order), gdiplus (GdipFlattenPath never ended on some curves), windowscodecs (GIFs), dwrite, d2d1, combase, evr.
- wineps4.drv, audio.c: the time in an audio position overflowed after 25 hours of uptime (our own code).

**Corrected in the picked fixes**
- mfreadwrite: with the last pictures drained one by one, a source reader with a callback was never told that the
  video ended when nothing was left in the decoder, and one without a callback that read sound and pictures to the end
  refused to seek (MF_E_INVALIDREQUEST), so a video couldn't start again. Every read is answered and no request stays.
- mf: Wine's "Discard end of presentation on IMFMediaSession_Stop" (bf8fec87a81c) was taken out: a program that starts
  the video again at MEEndOfPresentation got no picture any more, and MESessionEnded stayed away after a Stop there.
- server: a window property set by number and then by name (or the other way) kept the wrong count of its atom.
- msi: a custom action that ends in an exception other than a page fault counts as failed, not as done.

**Left out on purpose**: everything DXVK replaces (d3d8 to 11, dxgi, wined3d), the VC runtimes' version bumps, dsound's new
resampler, the msxml3 and winhttp stream rewrites, opengl32's refactors, winegstreamer's new stream freeing (upstream
redid it twice; it frees what isn't its own here).

**Tests (PC)**: Wine's own tests of the parts changed, about 300 units in 64 and 32 bits with the DLLs before and after.
None got worse. Went from crashing, hanging or failing to passing: ntdll exception (64-bit), threadpool and file; kernel32
module (64-bit); msvcrt and ucrtbase scanf; msvcp60 string; msvcp90 ios; msvcp140; gdiplus image; win32u (64-bit); qasf
asfreader; ws2_32 sock (closesocket of a duplicate); d3dx11 (all but 10 of 4138 checks, which DXVK answers
differently); amstream ends (2 checks left).
tests/winefixes.c checks 16 more things in one program (`winefixes.exe`, `winefixes32.exe`; "0 failed" at its end) and
can run on the console. Media Foundation was tried with small programs on test.mp4 and test.wmv: the source reader to the
end, seek and flush, with and without a callback, one stream and both; a media session started again at its end. All
pass, some failed with v01.56. Four reads at once at the end of a video: one now and then stays unanswered, v01.56 does it too.
A pad read by 12 threads of two programs while it comes and goes: no hang, one controller. XInputGetState takes 0.03 us
(0.015 before), an empty slot 0.07 us, 1 to 2 us when several threads read the same empty slot.
Not covered by a test, read only: the server's list and thread fixes, vcruntime140_1, 32-bit exception filters, combase,
d2d1, evr, the media engine's loop (this PC has no sound for it), wusa, xWMA, the audio position.
The whole app links for the PS4 ("segments OK", wineps4 and wineps4lite). Nothing ran on a console.

**To rebuild**: the Unix parts (ntdll, server, win32u, crypt32, opengl32, ws2_32, winegstreamer, wineps4.drv) and every PE
DLL: headers and the shared d3dx9, xinput, dinput, msvcrt, msvcp and faudio sources reach many DLLs. wineps4.drv/audio.c
changed: remake wine-overlay's copy and patches/wine-ps4.patch.

### The merged version, on a PC

All host tests pass on the merged sources (alerts, fast waits in six parts, freed memory, scaling, engines, padowner, display,
vm-trim, vm-release, gpu-hang, ime-worker; ps4-kit: heap, signals), and those that have an old way fail with it. winefixes:
0 failed in 64 bits (it needs a display driver: without one "a window property set by number" fails, as no window is
made). Granny Remake comes through its menus into a level on DXVK (5.5 minutes, no crash). The package's Wine is built with
`make -k`: three files of wineps4.drv's Unix side only compile for the PS4, and without -k everything after them stays old.

## v01.58: the whole of it (2026-12-26, untested on a console)

Built and tested on a PC only; no figure below is a console's. Each part has a section of its own after this one.

| Part | What a game or the user gets | Off or on, and where |
|---|---|---|
| Vulkan command thread | the driver's half of DXVK's recording on a second thread, `vk-commands` (Direct3D 8 to 11, 32 and 64 bits) | WINEPS4_VK_THREAD=0, WINEPS4_VK_DESCRIPTORS=0; WINEPS4_VK_BATCH=0 is all three off |
| Fast waits | a wake looks at its object's own waiters | the old way: WINEPS4_SYNC_WALK=1 (general only, WinePS4 started again) |
| Memory copies | ntdll's and the C runtimes' memcpy, memmove, memcmp | WINEPS4_FAST_COPY=0 |
| A thread's own priority | no wineserver requests | WINEPS4_QUICK_PRIORITY=0 |
| Main thread first | off at first; for one game that is short of cores | WINEPS4_MAIN_FIRST=1 |
| The driver | compiled with a profile; no frame pointers in the eboot | at the build: WINEPS4_MESA_PROFILE=0 |
| GPU hang trace | writes no file while the GPU runs; the full recorder is a switch of its own | RADV_PS4_TRACE=1, RADV_PS4_FLIGHT=1 (both off at first) |
| Frame rate report | what a frame costs, by thread and place | WINEPS4_FRAME_REPORT=1 (off at first) |
| Memory from many pieces | programs and the GPU's driver put new memory together from short runs | the programs' part is off since v01.60: WINEPS4_VM_PIECES=1; RADV_PS4_PIECES=0 |
| Shaders in one file | a program's compiled shaders read in one go as it starts, from its second start on | WINEPS4_SHADER_PACK=0 |
| Reading ahead keeps its place | only with WINEPS4_READ_AHEAD on: the level's data isn't thrown away in the menu | WINEPS4_READ_AHEAD_STEADY=0 |
| Updates | the newest release is looked up and downloaded to /data/pkg | WINEPS4_UPDATE_CHECK=0, WINEPS4_UPDATE_DOWNLOAD=0 |
| Starting | a program chosen again while Windows or it starts is started once | - |

All but the general ones are also on a game's own page. An empty value there (`RADV_PS4_TRACE=`) takes the general one away
for that game: the default, so off for the trace, the recorder, the report and Main thread first, on for the rest.

**Threads that are new**: in a game's process one `vk-commands` for each Direct3D device (four at most), and with the report
on its own one; in the desktop one for the updates (below every program's threads, and it does nothing while one runs).

**A game crashes, stands still or draws wrong and did not in v01.57**: on its page, one after the other, 1. Vulkan command
thread off, 2. Vulkan call batching off, 3. Graphics memory from many pieces off (first of all for a wrong picture or a GPU
hang), 4. Fast memory copies off, 5. Quick thread priorities off, 6. Memory from many pieces off; then in Settings > Diagnostics
7. Fast waits: walk every wait on, and WinePS4 started again. The first that helps names the part. If the GPU hung (the
program was closed after 2 s, /data/Crema/gpu/gpu-hang.txt), the GPU hang trace for one more run; the flight recorder only
when the PS4 closed the app and there is no gpu-hang.txt.

**A game is slow**: first that neither GPU switch is on (a toast says so as it starts). Then Frame rate report for one run; then
Vulkan command thread off and on in the same place, above all for a 32-bit Direct3D 9 game that fills all cores, and
Main thread first for one whose main thread is "ready with no core". One switch at a time.

**From v01.57 to this**: the prefix, the settings and the shader cache stay. app/package.sh lists every DLL of system32 and syswow64
with its checksum, and the console copies those whose line is new; sizes don't count. Tried on the PC with the app's own functions and
both builds' DLLs: 68 copied (42 of them have the size they had), all 1421 this build's after it but DXVK's ten and one the user
had put there. A setting saved as RADV_PS4_TRACE=1 stays on, and is the light one now.

**Seen only with the parts together**
- The report's samples come with the profiling timer's signal, which the kernel gives to the thread that used the time only when it
  takes it. `vk-commands` had it blocked: on the PC all 455 samples of such a thread were its sleeping neighbour's, whose sleep each one
  also broke off; with the signal taken, none. A thread that works for a game must not block SIGPROF, nor SIGXCPU (hang.log's stacks).
- The guard kept a priority by thread id, and `vk-commands` could be given an ended thread's id and with it that one's priority: the
  kit forgets it as a thread starts (ps4_guard_thread_began).
- A fault on `vk-commands` is no Windows exception (no TEB): ps4-kit's crash handler writes crash.log and would have ended the process with
  its GPU work running. port/ps4_wine_port.c's ps4_crash_restart ends it like any program. Not tried on a console.
- With the command thread on, the report has the driver's work under `vk-commands`, and few Vulkan crossings on `dxvk-cs`.

**Open after the last runs on the PC**
- One crash nobody could repeat: the 64-bit Direct3D 11 test program, in its first second of drawing, with the PC's stand-ins for the fast waits and
  the report on. d3d11.dll+0xf14b7 (DxvkResourceAllocationPool::alloc, on the program's own thread) read 0000002000000001: its list of free
  allocations pointed at memory that was in use again, by the look of the values. 1 of about 4050 starts of this version, 0 of 1261 of v01.57,
  which is too few to say whether it is new. If a game's crash names this place: Vulkan command thread off, then the old waits, then Fast memory
  copies off, one at a time.
- At a frame rate cap the command thread costs Granny Remake about 5 ms of CPU a frame more on the PC (all threads 51 for 46), at the same 60 fps: its
  render thread waits by calling NtYieldExecution, some 15000 times a frame, and waits longer. As before with WINEPS4_VK_THREAD=0; no such
  difference without the cap. On the console it matters if that thread takes a core another one needs: compare "ready" in the report, on and off.
- setupapi reads devinst_table without a lock: six Direct3D devices made at once crashed there once in 51 runs. Wine's own, in v01.57 too.
- Run last, with the release build's ntdll.so and winevulkan.so: Granny Remake into its level twice, 60 fps at its cap, no crash. The second time with a
  list to read ahead from: 1434 MiB given out of it, 29 MiB read by the game itself, and the level's data was still there after the menu.

**To rebuild**: everything (Wine's DLLs of both widths, installed; Mesa; the eboot). winevulkan.dll, ntdll.dll, wow64.dll and the eboot must be of
one build; app/package.sh stops when an installed DLL isn't the one built. Before the package, from Wine's `ps4` branch as it is built:

    W=~/wine-ps4-build/src/wine
    git -C $W format-patch --stdout wine-11.0..ps4 > patches/wine-ps4.patch
    cp $W/dlls/wineps4.drv/*.[ch] $W/dlls/wineps4.drv/Makefile.in wine-overlay/dlls/wineps4.drv/
    cp $W/server/ps4_input.inc wine-overlay/server/

**To look at on the console first**: "Windows' DLLs: ... copied" in wine.log at the first start; a 32-bit and a 64-bit Direct3D game with every switch
as it comes; "DXVK's command thread had to wait" in wine.log; then the lists at the end of the sections.

### Updates from GitHub

User: a detector for new updates on GitHub that downloads them to /data/pkg.

- **Files**: shell/updateinfo.h decides (versions, which release and package, a part's and an answer's plan, pauses, the
  card's words; no system call: tests/updates.cpp), shell/updates.cpp does (one thread, the .part, updates.txt),
  shell/webget.cpp is the desktop's HTTPS and shell/webdata.h its JSON and SHA-256, both taken out of d3dversions.cpp, which
  uses them as before. The updates have a job and a status of their own: a download of 2 GB never keeps the Direct3D versions'
  or the Windows components' waiting. New in the JSON for both: half of a surrogate pair alone is U+FFFD.
- **What is asked, when**: GET api.github.com/repos/iHaiDeeZ/WinePS4/releases?per_page=30, 5 s after Windows is up, then 6
  hours after the last answer (updates.txt `checked`; a clock standing before it counts as due), never while a program runs. No answer at
  all, or a list that broke off on its way: again after 30 s to 30 minutes, silently. Check now: at once, with the reason when it fails (a refused certificate: the PS4's date).
  One question more when the file on GitHub isn't the one its release told of (404, another size or checksum).
- **What is taken**: the highest version above this one among published releases that are no drafts or prereleases (numbers compared as
  numbers; a tag that is no version is passed over). Its package must be named WinePS4-v<the tag's version>.pkg exactly, be uploaded, come from
  github.com/iHaiDeeZ/WinePS4/releases/download/, have 64 MiB to 16 GiB and a sha256 digest. Otherwise the card says what is wrong, and
  an older release isn't taken in its place. HTTPS only, redirects too.
- **wineps4lite is no other package**: it is wineps4-lite.bin, the app without the GPU's driver for Windows' background programs, inside the same
  .pkg (app/package.sh). The desktop runs in the whole image alone, so one updater is there and one package. Should a package of another
  kind ever be released, it needs another file name: the exact name keeps it out.
- **The download**: written to WinePS4-v01.59.pkg.part, hashed as it arrives, fsync every 64 MiB; updates.txt notes first whose part it is (the
  release's checksum). A connection that ends: after 5 s, 15 s ... 30 minutes, ten times without getting 16 MiB further than any try before (the same bytes again, from a
  server without ranges, don't count), then not before the next check. It goes on with a Range request; 200 in place of 206, a wrong Content-Range, 416, a part too long or of another checksum: from
  the start. After a restart the part is read once for its checksum; within one run it isn't. A wrong checksum twice: that file no more by
  itself (`bad`). Then the final name, only if nothing has it. A file there already is read once and noted by size and time
  (`seen_*`); another one is left and said. Deleted afterwards, the package isn't fetched again by itself (`had`).
- **Games**: the thread has PS4_PRIO_WEB, and stops (the connection closed, the part and its checksum kept) as soon as programs_running or the
  process list (ps4_is_open_program: launchers and installers too, whatever the name; not C:\windows, services, crash handlers and updaters)
  has a program; it goes on 10 s after the last ended. So with Steam open it waits: Download now goes on whatever runs. While it waits its
  turns take no lock and no memory (at that priority it could lose its core in the middle of the heap, which wineserver shares). A
  launcher's service with a name not in that list that never ends would hold the download for ever: wine.log's process names tell.
- **Toasts**: once a version (`told`, `told_ready`, `told_space`; noted within a second, not when the download returns). "Downloading" is said only
  once there is room; too little room is said by itself. They wait while a program is in front or one started from the Library has
  no window yet, and one that is up goes as soon as a program comes in front.
- **The end of the app**: updates_end from ps4-kit's exit hook (ps4_kit_set_exit_hook: exit() there asks the shell to close the app and runs no
  atexit function) waits 3 s at most; what the thread uses is never destroyed. Remove WinePS4's files: it stops first, and its .part goes too. A restart (LoadExec) just cuts it off.
- **Settings > System**: memory and storage are side by side now, the cards below moved up, Updates is the last (640 to 808 of the
  page's 920 px, the four lines below it to 910).
- **Test builds**: `WINEPS4_UPDATE_VERSION=01.50` in env.txt: WinePS4 takes itself for that version (an installed v01.58 finds the
  newest release then; restart WinePS4 after it). A build without a version (00.00) checks and downloads nothing by itself. Another address or
  folder only by macros at the build (WINEPS4_UPDATE_API, _RULES, WINEPS4_PKG, ...: updates.cpp), as tests/updates-net.cpp does.
- **Tested on a PC**: tests/updates.cpp; tests/updates-net.py, 43 cases with a local server (cut connections, no Range, a wrong Range, wrong checksum, size and
  certificate, 404, 403, 5xx, a program starting, stop, kill, restart, someone else's file, no space, leaving meanwhile). All pass on Linux, with
  --sanitize too. The card was drawn on the PC with the desktop's own code.
- **To look at on the console**: the check a few seconds after the start (wine.log: "wineps4: updates:"), a download with a game started and
  ended in the middle, rest mode in the middle, the time reading a 1.9 GB part takes after a restart, GoldHEN's Package Installer seeing the package.

### The GPU hang trace and the flight recorder

**GTA IV at 2-4 frames a second in the city: a switch left on, not v01.57's changes.** Settings > Diagnostics > "GPU hang
trace" (RADV_PS4_TRACE=1) was on for every program, from Granny Remake's hangs. With it Mesa's PS4 layer also ran its
flight recorder: at every submission it read the whole command stream and up to 2048 pieces of 1 KiB of what that points
at from uncached memory, and wrote them to /data/Crema/gpu/flight, two writes a piece. The switch's text said "costs some
speed".
- Shown by two runs of the same v01.57, the trace off on the game's own page the only difference in the settings: logs/gta4
  (on) 2.5-3.9 frames a second in the city, GTAIV.exe 13-19% of the 7 cores, GPU busy 5-7% of the time; logs/gta4-run2 (off)
  35-59, 58-67% and 52-76%. The slowest streets: 35-41 now; 23-26 (v01.12b), 28-31 (v01.13), 34-45 (v01.16), 37-43 (v01.24).
- The sum fits: 36 submissions a second got in, 28 ms each, and GTA IV makes about ten a frame there: 280 ms. A submission's
  record is some 644 writes and two files opened, 360 KiB copied out of uncached memory, and the same memory read again word
  by word for the pointers in it.
- **The general switch was still on after that run**: every other game goes on slowly until it is off (Settings >
  Diagnostics > "Profilers and logs off").
- The two are apart now (mesa-ps4-recorder.patch):
  - RADV_PS4_TRACE=1, "GPU hang trace": each draw's mark, and no file while the GPU runs. RADV_PS4_TRACE_WAIT is as it was.
  - RADV_PS4_FLIGHT=1, "GPU flight recorder" (Diagnostics, and a game's page): the recorder, and the marks. Only a GPU fault
    needs it, where the PS4 closes the app with nothing written. Its text says games run many times slower.
  - Empty or 0 is off for both (RADV_PS4_TRACE=0 used to be on).
- What a hang report had from the recorder is now taken once the hang is found (ps4_flight_at_hang), in the same files and
  the same form: ib-N.bin and mem-N.bin of the hung submission and the one after it, code.bin with its shaders,
  progress.log with the buffers mapped and freed last. The hung submission's are written before the text: the text alone took
  0.57 of the 0.6 s the report had in Granny Remake's run 1. With the trace on it has 1.5 s now.
- **The draw is named for certain.** The ids start at 1 in each command buffer, a submission chains several, and the id in
  memory can be an earlier submission's (Granny Remake's run 2: 28, where the hung submission has 6). Each mark now has a number of
  its own behind the id (radv_cmd_buffer_trace_emit), and gpu-hang.txt says at its top where the last mark written is, or
  that the hung submission has none written. It no longer depends on which Vulkan device of the program was made last.
- Found on the way, without any switch too:
  - gpu-hang.txt looked for the hung submission among the last 16. A game that had sent more behind it got a report of one
    line (logs/v01.49-137: completed 2025, submitted 2071, 54 bytes); the recorder's files had hidden that. It looks among
    the last 512 now, as many as can be under way, and at all of a submission's command streams, not 8.
  - A thread that waits 2 s for something else while the GPU goes on made a report too, and a program writes only one: a
    real hang later had none. The hang watch writes its own over it now.
  - The report waited for the device's lock, which a thread can keep for good once the GPU has hung. It waits 0.1 s now.
- When a program starts from the desktop with either on (its own settings page before the general ones), a toast and a line in
  wine.log say so. A game Steam starts gets no toast; Mesa's own line in wine.log is there for it. "Profilers and logs off"
  turns both off; a game's own page keeps what it says.
- ps4-kit's other ports: nothing changes. They have Mesa from the kit's own series, which this patch isn't in. Should it go
  there: an app with no ac_ps4_gpu_hung (WinePS4's hook for the hang watch) keeps the recorder with RADV_PS4_TRACE=1, which is what
  Crema's "GPU fault recorder" sets it for; RADV_PS4_FLIGHT=0 gives it the marks alone.
- tests/gpu-recorder.py, on the PC: Mesa's whole PS4 layer with a stand-in for the GPU and a stream like GTA IV's (36 KiB of
  commands, 320 KiB of memory). A submission: before 0.7 ms, 2 files opened, 644 writes, 361 KiB; now some microseconds and
  none, as with no switch. (The PC's memory is cached; the PS4 took about 28 ms.) Hangs with 46 submissions behind them: a
  plain one, one in the third of three chained command buffers, one before the first draw, one after a false report, with the
  lock held, with a second device come and gone. tests/gpu-trace-notice.py: the toast.
- Not measured: what the trace alone still costs in a game on a console (it waits for each draw before the next). Not tested on
  a console: the marks, the hang's files, the 1.5 s, the toast.

### Frame rate report

Granny Remake's level runs at 33-39 a second (v01.57, logs/run5) with the GPU busy 7.5-10 ms a frame: the main thread is
the limit, and no log said what it does. Settings > Diagnostics > **Frame rate report** (WINEPS4_FRAME_REPORT=1, also on a
game's page; off by default) answers it from one run: every 10 s a block in wine.log for the program that shows frames.

What there was, and why it wasn't enough:
- Code profile: a sample every 1 ms of CPU time (one core's busy thread: 1000 signals a second), printed as 4 KiB pages of
  absolute addresses. No module, no function, a thread in the kernel looks like one in libkernel's code, no frames.
- Thread profile: every thread's CPU, ready and asleep in percent and what it slept in (the kernel's word: uwait), for all
  programs, in long lines. Not per frame.
- Syscall profile: counts for the whole program, no thread, no time, and not the calls that aren't system calls (all of
  DXVK's Vulkan calls).
- 32-bit call test (WINEPS4_CALL_PROBE): measures one kind of call as a program starts. Nothing for this.

A block (scripts/frame-report.py reads them):

    frame report 7 of Game.exe (pid 242): 10.0 s, 351 frames, 35.1 a second, 28.49 ms a frame, the longest 64 ms; GPU ...
    fr242.7 t ..  the 6 busiest threads (and the main one): ms a frame of CPU, ready with no core, asleep and in what
    fr242.7 x ..  the busiest two, one always the main thread: crossings into the Unix side a frame and their ms, by name
    fr242.7 s ..  their samples: game, dxvk, wine (its Windows DLLs), unix (its Unix side and the driver), kernel, other
    fr242.7 c ..  their 25 places with the most: exe+1a2b3c0 (a function by the DLL's exception table), sys454, unix+...
                  ("~" for "+": no bounds known; most of the C library in wineps4.bin has no unwind record)
    fr242.12 r/m  every sixth block, the main thread's last minute: its time by the megabyte of the exe, ~100 places

- The samples are Code profile's (port/ps4_codeprof.c), one every ~11 ms of CPU time. 11 ticks of the kernel's clock, not
  10: the timer counts all cores' threads at each tick, so a number that shares a factor with the count of busy cores
  would keep hitting the same core. Is the address behind a syscall instruction, the time was the kernel's, and the call's
  number is read from the code in front of it.
- The CPU time is the kernel's own count (exact); ready and asleep are from the looks of the starvation guard, 4 a second,
  which ps4-kit hands on now (ps4_guard_set_look): 40 looks a block, so a share of 10% is 10 +- 5 in one block, +- 1.4
  over two minutes. Without a guard the report looks itself.
- The crossings are counted by the thread itself on the dispatcher's trace path (ntdll/unix/loader.c, no lock), system
  calls and Unix calls (syscall_trace & 2). Their ms contain their waits, and a call that calls back into the program
  contains the calls made there: the total can count time twice. The PS4 gives an ended thread's id to the next new
  one, whose calls go on in the same counters. Only a program that has the report counts (ps4_frame_report_on): not
  Windows' background programs and launchers' helpers, which inherit the setting.
- Nothing is reported before the first frame, and what was gathered until then is dropped: the first block is of its own
  10 s, not of the start.
- Each line goes to the log in one write of at most 512 bytes (FreeBSD's PIPE_BUF). Lines written with stdio have been
  torn by other processes' lines in every wine.log of this game so far (2-4 a run).
- The m lines are there because an engine's time is flat: in Granny's menu on a PC the 25 places had only 58-72% of the
  main thread's samples, in the level 50-68%; the minute's 90 have 69-77%, the megabytes nearly all of the game's own code.
- A block is 2.1-3.2 KB, one with the minute's lines 4.6-5.4 KB (the game on a PC; made to stay under 6).

Read it: `python3 scripts/frame-report.py wine.log --from 330 --to 450 --elf <build>/wineps4` (the ELF of that very build:
names for "unix+..."). "exe+..." are offsets in the game's exe, the same on a PC: perf there says who calls them.

Not seen by it: which function called the one that ran; what the frame thread or a worker is waited for (only that the main
thread waits, and in which call); code that runs right after a clock tick is met more or less often than its share, as in
every profile on the kernel's clock. Time in a page fault counts for the code that touched the page.

Tested: tests/framereport.c (53 checks: the kernel test on made-up code, the timer on this machine, joining, classes, the
waits' sharing out, the unwind table, the minute, a window without frames or looks, the fullest block 5175 bytes),
tests/framereport-table.py (the script), ps4-kit's guard test ("a look is handed on"). The unwind table's reader on this
build's ELF: 74652 of its 76960 functions by their own start, 2300 without bounds (musl), 8 (OpenSSL's assembly) by another
start. In a PC's Wine (tests/framereport-pc.c gives it Linux' figures): a small Direct3D 11 program whose main thread does a
known piece of work shows it (exe+1480, 3.0 of 3.5 ms), also with a thread made and ended in every frame. Granny Remake
through its menus into the level: 38 blocks, no crash, 2.1 to 5.4 KB a block (the build before the last changes: crossing
counters, whole lines, the first window, names without bounds; that run also had other jobs beside it, its ms mean nothing).
Its shares there: 80% of the main thread's CPU time in the game's own code, 29% in the megabyte at exe+1f00000 (exe+1f456f0
14%, exe+1f3fc10 7%). perf on another run in the level (4269 samples, no report): 92%, 26%, 19% and 3%: the first function
and the megabyte hold, the second function's share doesn't.
Not tested: anything on a PS4; a 32-bit program with a window (a 32-bit console program ran, with and without).
Cost on a PC: its thread 0.3-0.9% of a core, about 50-180 signals a second, a crossing 28 ns more on a quiet machine and
40-80 ns on a busy one (32-bit: 105-115). On the PS4 not measured; the block's first line says what its thread took there,
without the crossings' and signals' part.

Files: port/ps4_framereport.c, port/include/ps4_framereport.h, port/ps4_codeprof.c, ps4_main.c, app/CMakeLists.txt,
shell/desktop.cpp (the switch, the page's, "Profilers and logs off"); Wine: ntdll/unix (loader.c, virtual.c the modules,
signal_x86_64.c, server.c, thread.c, unix_private.h), wineps4.drv/vulkan.c (a frame shown); ps4-kit: ps4_kstate.c,
ps4_kit_diag.h. **To rebuild** for this part alone: ntdll's and wineps4.drv's Unix sides and the app, no Windows DLL; wineps4.drv/vulkan.c
changed: remake wine-overlay's copy and patches/wine-ps4.patch.

### A draw's way to the GPU: DXVK's command thread halved in two

**Why.** A game with many draws waits for one thread, DXVK's `dxvk-cs`: about half of its time is DXVK's own work, the
rest the crossing into Wine's Unix side and the driver (RADV), one after the other on one core. In GTA IV's slow stretch
it ran 88% of a core while the seven cores were 59-63% used.

**What changed** (Wine, dlls/winevulkan; scripts/gen-vk-batch.py; shell/desktop.cpp)
- **A command thread.** What `dxvk-cs` records goes to a 512 KiB ring (loader.c), and a thread of the Unix side
  (`vk-commands`, vulkan.c) runs the driver's half beside it. 32-bit and 64-bit programs, Direct3D 8 to 11. A submission
  and a pool's reset wait for their own command buffers only, a destruction for all; making objects, waiting for fences
  and reading queries wait for nothing. Only a thread DXVK named `dxvk-cs` gets one (it records alone, from Begin to End):
  Direct3D 12 and programs that use Vulkan themselves stay as they were. At most four; a fifth device records as before.
- If `dxvk-cs` has to wait too often (256 times within 512 KiB recorded) it does all itself for 10 s, then tries the ring again: two
  threads that take turns are slower than one. wine.log says so once ("DXVK's command thread had to wait ..."). Seen with DXVK's
  descriptor sets before those calls stopped waiting: 5 fps for 270. (The first draft gave the ring up for good, without a word: a
  loading screen could have cost the whole game its second thread.)
- With WINEDEBUG=+vulkan there is no command thread: the thunks' traces need Wine's thread block, which it doesn't have (it crashed).
- vkEndCommandBuffer then answers "success"; an error of the driver's goes to the next vkQueueSubmit.
- **Fewer crossings.** PipelineBarrier2, SetDepthBias2EXT, SetEvent2, BeginRendering, CopyBuffer2, the image copies, blits and resolves
  and PushConstants2 are recorded in 32-bit programs too. They were what sent GTA IV's batches.
- A recorded draw takes about 50 instructions in the program's code (a buffer check and the stores), no call, no memcpy. The 32-bit code
  there is built without SSE: 16-byte loads of values just stored one by one stalled. The five calls with float parameters are left out of
  that (VK_WORDS_BEGIN/END, written by make_vulkan): without SSE they went through the x87 unit.
- **Descriptors.** A constant buffer's descriptor (vkGetDescriptorEXT) is written by winevulkan.dll: address, size, and one word
  that is the same for all. At the start 40 of the driver's own are compared with that; if one differs, the driver writes them all.
- **A bug since v01.06: 32-bit programs drew with wrong blend factors.** The batch copied one of the four floats of
  vkCmdSetBlendConstants (vk.xml gives them as `[4]`, without a length); green, blue and alpha were whatever lay behind it.
  Also vkCmdSetFragmentShadingRateKHR's second operation. Wine's d3d11 test_blend failed in 32 bits and now passes as in 64.

**Off switches** (Settings > Diagnostics, and per game): "Vulkan command thread" WINEPS4_VK_THREAD=0; "Vulkan descriptors made here"
WINEPS4_VK_DESCRIPTORS=0; "Vulkan call batching" WINEPS4_VK_BATCH=0 turns all of it off. "Vulkan batch log" also says which calls waited.

**Measured on the PC** (test programs, not in this repository: d9.c with GTA IV's habits and d11.c with Unreal's; DXVK, winevulkan and RADV as on the PS4,
no GPU). `dxvk-cs` stepped through 12 million instructions, so other jobs don't matter; instructions for a draw (the program's side for each draw recorded, the driver's for each it ran):

| test | before | now | only the thread off | batching off |
|---|---|---|---|---|
| 32-bit D3D9, 1500 draws | 6900 | 2900 | 5400 | 5000 |
| 64-bit D3D11, 1000 draws | 5250 | 2500 | 5450 | 5200 |

- So about half of `dxvk-cs`'s instructions are gone from it (58% and 52%). Most are not saved: `vk-commands` runs the driver's part, 2550 and 2800 a draw. Both threads
  together: 5450 for 6900 in 32 bits, 5300 for 5250 in 64. A model of the Jaguar's instruction cache (32 KB, 2 ways) misses 94 times a draw before and 26 now
  (32 bits), 214 and 23 (64 bits). The crossing's own system calls aren't in these numbers.
- With the thread off a 64-bit program's `dxvk-cs` does about 4% more than before; with batching off it is as before. (32 bits: the old batching costs more instructions
  than none; it saves the system calls, which these numbers leave out.)
- CPU time of `dxvk-cs`, divided by the program's own thread's in the same run, whose work doesn't change; four rounds in turn, median (lowest-highest):

| test | before | now | only the thread off |
|---|---|---|---|
| 64-bit D3D11, 6000 draws | 2.17 (2.12-2.19) | 1.53 (1.51-1.54) | 2.35 (2.22-2.41) |
| 32-bit D3D9, 6000 draws | 1.36 (1.32-1.43) | 0.89 (0.88-0.89) | 1.08 (1.06-1.09) |
| 32-bit D3D9, 1500 draws | 1.44 (1.43-1.52) | 0.91 (0.90-0.96) | 1.19 (1.16-1.27) |
| 32-bit D3D11, 6000 draws | 2.35 (2.21-2.46) | 1.60 (1.58-1.69) | 1.99 (1.97-2.02) |

- `dxvk-cs` has 29 to 37% less to do. All threads together: the same in 64-bit D3D11, 23% less in 32-bit D3D11, but 5 to 9% more in 32-bit D3D9 (two
  threads that wake each other), where the thread off is the cheapest in all (8 to 11% less than before). With the thread off 64-bit D3D11 costs 8% more
  than before: there WINEPS4_VK_BATCH=0 is the way back.
- So it needs a core that is free. A 32-bit D3D9 game that fills all of them may be better off with "Vulkan command thread" off.
- The PC's CPU is not a Jaguar and WSL gives no cycle counts. On the PS4 a 32-bit crossing also costs two system calls, which Linux doesn't
  show. The ring's cache lines go from one core to the other; between the PS4's two groups of four cores that is slow, and the PC can't show it.
  **No console has run this**; what a game gains there has to be measured (switch "Vulkan command thread" off and on in the same place).

**Tests.** Wine's own Direct3D tests on DXVK and llvmpipe, before and after. 64-bit d3d11: 4,489,112 checks, the same 4,775 fail in both; run
over and over beside other jobs, a query or a counter now and then reads 0 or isn't ready in time: in 5 of 63 runs before, 1 of 65 after (29 of those with the build that keeps giving the ring up). 64-bit d3d9 and d3d8
visual: the same 1,280 and 217. 32-bit d3d11 in 17 parts: the same, less the four blend factor failures. 32-bit d3d8 visual and d3d9
stateblock the same; d3d9 visual the same 821 lines up to the same crash in DXVK. Pictures of d9.c and d11.c (32 and 64 bits, also with a texture made and
destroyed every few draws): the same bits before, now, with each switch off, and with a build that gives the ring up at the second wait and takes it again after 30 ms.
The ring's code of both sides alone (taken out of the source for a test that is not in this repository): random sizes, delays and start positions, also over the 4 GB wrap, and the thread sanitizer:
nothing. Left out, as they crash DXVK before and after: the texture creation, shared resource, keyed mutex, input layout and h264 tests. vulkan.c,
vulkan_thunks.c and desktop.cpp compile for the PS4 and use no instruction the Jaguar lacks.

**Looked at, nothing to gain**
- "The desktop drew a frame: 13-16 ms each" is the wait for the screen's next refresh, when a game nears 60 fps; 2.1-2.4 ms when it is slower.
  The desktop and wineserver use 0-6% of the cores. A frame in a window is copied once by its own thread; no lock is shared with the drawing threads.
- RADV's PS4 layer: a little bookkeeping per submission (about 600 a second in GTA IV), its scans and logs are off.
- DXVK's options: no default to change. Its compiler threads are as many as cores (8 at most in 32 bits), at the lowest priority, and
  only work while shaders are new. Descriptor buffers are on and are the cheap way: with them off `dxvk-cs` does more. Pipeline tracking is
  already off on RADV. Cached constant buffers (d3d11.cachedDynamicResources=c) made no difference on the PC, which can't show what
  the PS4's uncached memory costs.
- vkResetQueryPool still crosses, once per occlusion query: recording it could let a program read the query's last answer.

**To rebuild**: winevulkan's .dll for i386 and x86_64 and its Unix side (app/), and desktop.cpp. loader_batch.h and the new loader_flat.h are
generated: `gen-vk-batch.py [--flat] <dlls/winevulkan> <mesa's vk.xml>`. make_vulkan writes the VK_WORDS lines in loader_thunks.c.
patches/wine-ps4.patch has to be made again. All parts have to be of one version: the batch call's parameters grew by one field.

### What Wine adds on a game's threads (Granny Remake measured on a PC)

**Where a frame's crossings go** (PC, RADV without a GPU, the PS4's settings, in the level, capped at 60; 1201 frames):
- 6,023 crossings into the Unix side a frame. 5,450 of them are SwitchToThread, and 5,336 of those come from one loop:
  Unreal's render thread waiting for the RHI thread (exe+2fa8355: TryEnterCriticalSection, then SwitchToThread). They are
  waiting, not work. Without them about 570 a frame: ResetEvent 195, SetEvent 122, WaitForSingleObject 119, thread alerts
  64, SetThreadPriority 27.
- **The game thread makes 88 of them a frame** (SetEvent 29, waits 8, GetCursorPos 8, ...). 91% of its user time is the
  game's own code, the C runtime 2.2%, ntdll 2.9% (both sides); its system time is another 10%, with the kernel's own
  scheduling in it. So Wine is about 15% of the game thread's frame at most, on the PC: nothing done here can turn 30
  frames into 60. What limits the frame is the game's code on one Jaguar core.
- Two of the game thread's crossings a frame are requests to wineserver: SetCursor and WindowFromPoint, 105 to 150 us
  together on the PC. The game asks for both every frame. Not changed here; the next thing to look at for the game thread.
- dxvk-cs spends 6-9% of its time at one instruction, the ldmxcsr on the way back from each Vulkan call
  (__wine_unix_call_dispatcher). It could be skipped when the value is the same. Not changed: that thread isn't the limit.
- DXVK's frame limiter turns for up to a few ms before each frame, only while the game is at the limit
  (dxgi.maxFrameRate). Below it, it does not.

**Changed** (each with a switch in Settings > Diagnostics)
- **Fast waits look only at who waits** (off: WINEPS4_SYNC_WALK=1, when WinePS4 starts). Every SetEvent, ReleaseMutex and
  ReleaseSemaphore of every program walked the whole list of sleeping waits of all programs, with the table's one lock held,
  and woke threads (a kernel call each) with it still held. Each object's place in the table knows now how many blocks wait
  for it, and which one if it is one; nobody waiting means no walk. Threads are woken after the unlock. A wait that has been
  met gives its block back without the lock, the clock is read once and outside it, and ResetEvent on an event that
  isn't set, and SetEvent on a manual-reset event that is, change nothing and take no lock. (Not SetEvent on an
  auto-reset event: it is set for a moment while another thread's SetEvent hands it to a waiter. The first version took
  that for "set already": two threads asleep on one event, two others setting it at once, and in 958 of 30,000 tries one
  was left asleep for good. tests/fastsync twice; none in 90,000 now.) The table's layout changed: magic 0x4e535951,
  class 0x5037; **wow64.dll, ntdll.dll and the eboot must be from the same build**.
  PC, tests/fastsync cost, 200 threads asleep: one thread's set, take and reset 200 -> 26 ns a call; six threads at once
  2,500-2,900 -> 1,150-1,400 ns; two threads waking each other 43-56 -> 28-39 us there and back. The old way behind the
  switch takes as long as v01.57's own code. 200 sleepers is much; a game alone has fewer.
- **Copying and comparing memory** (off: WINEPS4_FAST_COPY=0). memcpy, memmove and memcmp of ntdll, msvcrt and ucrtbase
  (both widths) take small sizes with two overlapping loads instead of byte loops and branches, and ntdll's no longer go
  byte by byte (include/wine/ps4_fastmem.h). PC cycles a call, 64-bit: ucrtbase 24 bytes 26 -> 4, mixed 0-127 bytes
  116 -> 25, 4 KB 136 -> 102; ntdll 256 bytes 155 -> 17, 16 KB 7,318 -> 407; memcmp of 16 KB in ntdll 16,372 -> 1,059,
  in ucrtbase 1,411 -> 1,069. memcmp looks at the next 16 bytes only when the ones before are the same, so a program that
  gives a size past the end of its memory and counts on a difference before it still gets away with it nearly always.
  tests/crt/memtest.c: millions of random sizes, places and overlaps against a plain loop, none wrong. To rebuild: ntdll,
  msvcrt, every msvcr* and ucrtbase, both architectures.
- **A thread's own priority without wineserver** (off: WINEPS4_QUICK_PRIORITY=0). Unreal 5's background workers move between
  normal and below normal around every task: 27 times a frame, two requests each. A thread that sets its own priority
  (-2 to 2) keeps the value itself; GetThreadPriority from any thread of the program sees it. The first time through a
  handle still asks whose it is; closing the handle forgets it. Another program that asks (Task Manager) sees the old value.
- **The main thread first** (off by default; on: WINEPS4_MAIN_FIRST=1, also on a game's page). A program's first thread gets
  695 instead of 700, so it takes a core before the program's workers of the same Windows priority, and SetThreadPriority
  works on it (it has no effect otherwise: the first thread's pthread isn't known there). For Granny Remake to try: in the
  console's run the game thread stood ready with no core 4-8% of the time. Not for every program, as nothing of it is
  measured: the PS4 yields only to threads of the same or a higher priority, so a first thread that waits for its workers
  with SwitchToThread or Sleep(0) would no longer give them its core.

**In the game: no gain to be seen on the PC.** Four runs one after the other on a quiet PC, level start, capped at 60, no GPU
time, five spans of 10 s each; old is WINEPS4_FAST_COPY=0 and WINEPS4_SYNC_WALK=1. CPU a frame, first and second run: game
thread 6.39 and 6.80 ms new, 6.59 and 6.41 old; RHI thread 1.86 and 1.89 new, 1.83 and 1.79 old; all threads 37.5 and 38.9
new, 38.1 and 37.3 old. Two runs of the same code differ by more than new from old, so a gain or a loss of up to about
5% of the game thread's frame would not show. The gains above are of the functions by themselves. Whether the console gains
(slower cores, more threads asleep in the table, all programs on one lock) has to be measured there, with each switch on and
off. The two priority changes don't exist on the PC at all: only tests/priority.c has run them.

**Not changed, and why**
- The crossing itself: a 64-bit program pays no FS or GS switch on the PS4, only the registers and one xsave (restored only
  after a context change). At the game thread's 88 crossings a frame it is some tens of microseconds (reasoned).
- Cores: every thread may run on cores 0-6. Core 0 is the system's and showed 0% of ours, core 1 is shared with it (40%).
  Threads at 700 hardly get core 1 while the system's run there. Why the system gives nothing of core 0 isn't known.
- The time from a worker's SetEvent to the waiting thread running on the console is not measured, nor are page faults.

**Tests**: tests/fastsync (new parts turns, twice, mixed, cost; mixed: random waits, signals, pulses and closed objects
of 16 threads in two processes, and a look at the table some 100,000 times: never a sleeping wait that could be met),
tests/priority.c, tests/alert, tests/crt/memtest.c. For the first time the fast waits also ran under Wine itself on a PC
(port/ps4_ntsync.c in place of the kernel's driver, futexes for _umtx_op), and the game with them. Wine's own tests of
kernel32, ntdll, ucrtbase and msvcrt, both widths: the string, printf, heap, thread and rtl parts pass as before.
Building such a PC version: SIGUSR1 is 30 on the PS4 and 10 on Linux; ps4fs_lock_sig must know
the 10, or a suspended thread keeps the table's lock and everything stands still. Two more, neither from this change:
- kernel32 sync.c:393 and 397 fail with the fast waits, old and new: a mutex whose last handle is closed while one thread
  owns it and another waits for it. The waiter is not told when the owner dies: the table frees the object with the handle.
  Not mended; no game known to do it.
- ntdll's completion port test stood still once under load: its worker was more than 20 ms late, and waited on the next
  port, which has the closed one's handle value. Held for the test's own race, by its source and by where its threads
  stood, but it happened with the first version of the new waits, whose SetEvent could lose a wake-up. It didn't come
  again in 60 runs under load with that mended (nor in 364 of the first version and 1,062 of the old waits), so which it was isn't known.

### The driver compiled with a profile, no frame pointers

**Why.** The CPU is the limit in GTA IV and most games. For each draw the Vulkan driver (RADV) ran 1550-1750 instructions, and
its code is spread so widely that a Jaguar core, with 32 KB of 2-way instruction cache, would fetch much of it again for every
draw: 31 to 52 lines a draw in a model of that cache. No source change was needed for most of that, only another build.

**What changed** (WinePS4 only; ps4-kit and Mesa's source stay as they are)
- `scripts/build-mesa-gl.sh` compiles Mesa with a profile, `patches/mesa-radv.profdata` (2.3 MB): the compiler knows which way
  each branch goes and which functions are hot, inlines those and moves the rest out of the way. The PS4's own functions of
  RADV that differ from the PC's (submission, memory) are compiled without one. `WINEPS4_MESA_PROFILE=0` leaves it out.
  The shader cache stays valid: BUILD_ID leaves the profile out, and the compiled shaders are the same (below).
- `scripts/profile-mesa.sh` makes the profile, on the PC, without a PS4 or a graphics card (8 minutes): the same driver with
  counters in it, DXVK 3.1.1, four test programs (`scripts/profile/`) and Wine's Direct3D 8 and 9 tests. It takes the patches of
  build-mesa-gl.sh's PATCHES and LATER lists, and makes its source and build anew when they changed. It needs a Wine with X11
  and Vulkan (WINE_PC; the PS4's has neither). Run it again after a change of Mesa or its patches; with an old profile the
  changed functions only lose their gain (a profile of v01.57's source served v01.58's as well: only 3 functions of the shader
  cache on disk no longer fitted).
- One of the four, `vksets.c`, is a Vulkan program without DXVK: descriptor sets, render passes, secondary command buffers, draws in
  lists. Direct3D 12, OpenGL and Vulkan games record that way, DXVK never does, and functions no program ran are compiled for size.
- `app/CMakeLists.txt`: `-fomit-frame-pointer` for Wine's Unix side and the kit's runtime. clang keeps a frame pointer in every
  function for a FreeBSD target, even at -O3 (for Linux it does not); 67412 of v01.57's 77068 functions had one. Nothing reads them:
  crash logs scan the stack, C++ exceptions use .eh_frame, no assembly here pushes and then reads a local. 20372 are left, in
  libraries built earlier (OpenSSL, libc++, curl, FreeType...). An existing build folder takes the new flags by itself.
- `app/CMakeLists.txt`: the linker script puts the functions a profile calls hot (.text.hot.*) side by side at the start of the code;
  the driver's part that records draws lies within 200 KB there. Without a profile there are none and nothing moves.
- `install_dxvk` also compares the first KB of a DLL (it has the linker's checksum and time), not only the size: two builds of one DLL can
  have the same size (two builds of ucrtbase.dll here do), and the old one would then stay in the prefix.

**Measured** on the PC, DXVK's `dxvk-cs`, 1000-2000 draws a frame. Instructions and cache misses from single steps through 5
million instructions, repeated: instructions within 0.1%, misses within 0.4. The misses are a model of the Jaguar's cache (mean of four
places in memory) and move by some lines a draw with each link of the driver. NOT measured on a PS4.

| the driver, a draw | Direct3D 9 (32 bit) | Direct3D 11 (64 bit) | Vulkan with descriptor sets |
|---|---|---|---|
| as v01.57 | 1751 instructions, 31 misses | 1547, 52 | 5568, 179 |
| first profile (DXVK only) | 1418-1421, 3-5 | 1302-1306, 18-22 | 4682-4696, 79-82 |
| this one | 1419 (-19%), 6 (-81%) | 1311 (-15%), 22 (-58%) | 4405 (-21%), 58 (-68%) |

A profile made only from the other Direct3D did as well (1414 and 1268): it is no fit to the test.
Time of the whole thread on the PC (DXVK's part unchanged), 14 rounds in turn: Direct3D 9 -8.4% (rounds from -15.0 to +0.2),
Direct3D 11 -8.7% (-12.2 to -5.2, and one round of +36). That CPU rarely misses its instruction cache, a Jaguar pays some 25 cycles for each, so it could gain more
there; only the PS4 can tell. A frame gains less than the thread: the driver is about a fifth to a third of it.

**The same shaders.** The shaders of Wine's Direct3D 9 picture tests and three of the programs, compiled by both drivers: 897 cache files and the driver's own 79 shaders are the same byte for
byte (99 more files differ in a random id only, and the runs met 3 and 5 shaders the other did not). Wine's Direct3D 8 and 9 state block tests and the Direct3D 8
device test end alike with both drivers (the Direct3D 9 device test crashes with either: no graphics card).
The PS4's eboot builds, "segments OK"; the 310 functions with instructions a first PS4 lacks (AVX2, BMI2, FMA... in OpenSSL, zstd,
BLAKE3 and FFmpeg, which ask the CPU first) are the same ones as in v01.57. The driver's stack frames did not grow where it matters
(sum 1.45 to 1.43 MB; the pipeline compiler's largest 72 KB, as before).

**Tried and left out**
- **LTO**: 4-5% fewer instructions by itself, 2-4% on top of the profile. The PS4's linker is LLD 12 and can't read clang 21's
  files, so it would mean another linker for that.
- **-O2 for Mesa instead of -O3**: with the profile 6% more instructions and twice the misses. -O3 stays.
- **Wine's DLLs for the Jaguar** (winevulkan, kernelbase, ucrtbase, ntdll, 32 bit; -O2 and -O3 with -march=btver2): the same
  number of instructions a draw within 0.5%. Their hot code is short and straight; nothing to widen. They stay for any x86 CPU.
  In 64-bit programs all of Wine's DLLs together are 2% of the thread. No sound DLL shows in the 30 busiest threads of GTA IV's logs.
- **-fno-plt, -fno-semantic-interposition**: the eboot is one static file, thread variables are read directly; nothing to remove.
- **-march**: ps4-kit, Mesa and Wine's Unix side already had -march=btver2, the kit its own memcpy. (Wine's DLLs: above.)

**Not done: DXVK's own code** (25-35% of the thread in Direct3D 9, 35-38% in 11; upstream's release, for any x86 CPU). Its source here
lacks two submodules (dxbc-spirv, libdisplay-info) and 32-bit mingw is not installed; both are downloads. A build script and a
package switch are kept outside the repository until a DLL has come out of them and been measured.

### Stutters: memory in pieces, shaders from the disk, the level's reads

From logs/run4 and run5 of Granny Remake (v01.57 on a PS4 Pro). Built for the PS4 ("segments OK") and tested on a PC only.

**The 80 failed GPU allocations.** They are 40 requests of DXVK's, each asked twice, between 272 and 331 s: chunks of 256,
128, 64 and 32 MiB, one after the other, until a smaller one fitted. Nothing was lost by it, but every refusal waited for
the GPU to finish, gave back the memory in quarantine, had Wine's memory layer sort and return its free pages, and ended
reading ahead for good. In run5 one such round took about 70 ms, in run4 40 and 330 ms. They explain part of the frames of
100-300 ms; the one of 1396 ms isn't explained.

**Why 514 MiB free had no run longer than 14.** Direct memory is asked for as one physical run each time, and programs and
the GPU both took theirs from the start of the memory. What came back in between was too short for either (a program's chunk
needs 4 MiB, a GPU buffer its whole size): 1550 MiB free (largest run 1263) at the menu, 1001 (117) and 514 (14) in the level.

- **Programs' memory from many pieces** (since v01.60 off unless WINEPS4_VM_PIECES=1; port/ps4_wine_vm.c): new memory is put together from short
  runs, down to a page; only when there are none is a chunk cut, from the end of the largest run.
- **GPU buffers from many pieces** (RADV_PS4_PIECES=0 off; patches/mesa-ps4-pieces.patch): when no run is long enough, a buffer is
  mapped from several, at one address: the GPU sees addresses only. One of DXVK's chunks that is far too big for what is
  free is refused at once, and the wait for the GPU comes at most once a second for a chunk. The early refusal is for DXVK only
  (by its engine's name); other programs' buffers and Vulkan's own get the pieces, and are refused as before.
- tests/gpu-pieces.c plays the game's requests against a model of the kernel's memory. Up to v01.57: 740 GPU requests refused, 49 of
  them with nothing smaller either, 292 of the program's own; 1151 MiB free, largest run 6; a buffer of 31 MiB refused.
  Now: 60, all on purpose, none lost, none of the program's; 752 MiB free, largest run 118; the 31 MiB buffer is made. A tenth
  of the kernel calls. It is a model: its demand is harsher than the game's. tests/vm-trim.c: 2020 refusals before, 0 now
  (v01.65: not so with the settings the app ships with since v01.60; see there).
- Not known: programs' memory from pieces means more and smaller mappings (from 16 KiB up), which may cost the processor's address
  translation something; only the console can tell (compare with WINEPS4_VM_PIECES=0). With less than 384 MiB free and no
  run long enough, a small GPU buffer still waits for the GPU each time before it is made from pieces.
- The hang report compares the physical memory of buffers; those of several pieces are left out of that (they gave a false overlap).
- New lines in wine.log: "... MiB mapped in ... ms, its cache lines cleaned in ... ms", "... KiB in ... pieces". Cleaning
  a 256 MiB chunk's cache lines may be a good part of a long frame (about 70 ms, reckoned, not measured); these tell.

**Shaders in one file** (WINEPS4_SHADER_PACK=0 off; patches/mesa-ps4-pack.patch, src/util/disk_cache_pack.h). Mesa's cache is a file
a shader. In run5 the 1500th to 2000th came from the disk in 3.9 s in the middle of the level's load, about 8 ms each;
that was dxvk-shader's biord and getblk. A program's shaders are also written to /data/WinePS4/shadercache/packs/<program>.pack now,
in the order it asks for them, and read in one go by a thread as the program starts (12 MB). The old cache stays and is
asked when the pack doesn't have one; with that cache away the pack alone is enough. A half-written or damaged record is cut off, another driver's pack is begun anew, one process
writes, the first that has something to add, 64 MiB at most. **The first start fills the pack from the old cache; the gain comes with the second.** The driver's
build id stays v01.57's (scripts/build-mesa-gl.sh: LATER), so the shaders on the console stay valid. tests/shader-pack.c;
and RADV itself on the PC with 20 of a program's shaders: 20 files opened by the second start without the pack, none with it.
The shaders of the pack that nobody asked for stay in memory until the program ends (of the 12 MB; 64 MiB at most).

**Reading ahead lost its place in the menu** (WINEPS4_READ_AHEAD_STEADY=0 off; dlls/ntdll/unix/file.c). Many places of a file are in the
list more than once. One read again, a menu's music or pictures, was taken for its next time in the list, up to 2048 reads
further on; the place went there at once, and the level's reads before it were thrown away unread. A game run on the PC
showed it: 243 MiB lay ready as the level began to load, nearly none of it what the program asked for first. Reads far ahead move the place now
only when 64 come with none near the place, and a place read before doesn't count. (16 in a row were tried first and were too few:
in two of two game runs the menu read as many pictures one after the other that the list has only later, and the level was thrown
away again. Replayed: 64 keeps the place on three recorded runs, 32 and 128 on the two they were tried on. Waiting costs little: what is there is given all the same.)
- What is held goes back when the app has less than 448 MiB of direct memory left (looked at every 2 s), and no more is read ahead
  in that program: up to v01.57 the refused GPU buffers did that, and those are gone. "read ahead: ... MiB of memory left" in wine.log.
- tests/read-ahead.c: of a level's 400 reads after a menu none were there before, all are now; a part that is left out is followed,
  quickly or slowly; short of memory, all of it goes back.

**The game's settings threw away what the console had learned.** ps4-setup/copy-to-ps4.py sent the PC's read list with each copy of
the settings; the console's own (4375 reads by run4), with the levels played there, was overwritten. That and the lost
place above are the likely reasons why 324 MiB in run4 and 344 in run5 came from the disk while the program waited, after the menu
had stood idle for 50 s (which of the two did how much isn't known). The script puts the console's reads behind the PC's now, and read-list.txt is a new recording that goes on into the level (5635
reads, 1313 MiB).

**256 or 384 MiB** (granny-win64-shipping.exe.ini: 384 now). The level's load replayed on a model of the disk against its own list, the
best case (from before the change to 64, not repeated): 9.8 s of waiting without, 6.0 with 256, 3.6 with 384, 1.3 with 512. At the
menu run5 had 1550 MiB free, and reading ahead stops by itself below 640; 512 would come near that. Not measured on a console.

**The game itself on the PC** (a model of the disk, no GPU, the new read list; what came from where is exact, times say nothing: others
used the PC too). The level's load starts with some 290 MiB asked for within a few seconds; then about 450 more follow in 3 minutes:

| | the first 290 MiB: from memory / read by the program | the whole level |
|---|---|---|
| v01.57's code, 256 MiB | 0 / 281 | 226 / 495 |
| the place moves after 16 reads, 256 MiB | 1 / 264 | 194 / 446 |
| the place moves after 16 reads, 384 MiB | 0 / 280 | 224 / 348 |
| this version (64), 384 MiB | 285 / 6 | 656 / 84 |
| this version (64), 384 MiB, again (cut off before its end) | 284 / 5 | 388 / 33 |

How much shorter the load is on a console isn't known. The pack in the game: 1023 shader files read without it, 2 with it (one run, not repeated).

**9 submits a frame: left as they are.** Each costs about 0.6 ms of processor time (0.4 of it in the system's call, says a comment in the driver; run4, the menu: 190 a
second, 11-12% of a core), on the driver's own thread. The game's main thread, which is the limit, does none of it. DXVK has
no setting for fewer. Joining those that wait would be possible, but it would gain nothing where the time is lost.

**To look for in the next console log:** "mesa: shader pack: read, ... shaders" (from the second start), "found (... of them in the
pack)", "read ahead: ... given" growing during the level's load, no "vkAllocateMemory failed" of the driver's
(radv/ps4), and what is left of the frames over 100 ms. Wine's own line, "win32u_vkAllocateMemory Failed to allocate memory, res -2",
still comes for DXVK's chunks of 32 to 256 MiB that are refused on purpose: harmless, DXVK asks for a smaller one. GPU buffers from pieces have never run on a console: with a wrong picture or a GPU hang, RADV_PS4_PIECES=0 first.

### Granny Remake: what the main thread does, and what settings can do about it

The level runs at 33-39 a second on the PS4 Pro in base mode (v01.57, logs/run5) with the GPU busy 7.4-9.9 ms a frame, so
the main thread is the limit. It was sampled on a PC in the level (UE 5.6.1, D3D11, DXVK on RADV with a kernel that does
nothing, so no GPU time and no picture; no frame limit), and the engine's variables were switched back and forth in the
running game. A second person measured the main points again on a rig of their own. **Nothing here ran on a console.**

**Where its time goes** (6305 samples with the in-process waits, as on the PS4; a second start with 2406 samples agrees to
2-3 points)

| part | share of its running time |
|---|---|
| line and sphere traces started by the game's Blueprints (an "is it hidden from the camera" test and a plain line trace) | 22% |
| the Blueprints' own code | 17% |
| Slate: input, layout, paint | 14% |
| the scene's view, handing the frame to the renderer | 8% |
| the tick queue | 6% |
| Niagara | 5% |
| skeletal meshes, animation, cloth | 5% |
| cables against the level's collision | 3.5% |
| physics step | 3% |
| waiting for tick tasks, its running part | 3% |
| world tick, component sweeps, end of frame, timers, the rest | 13% |

- Two fifths are the game's own Blueprints and their traces. One function, the walk through the collision tree, is 15% of
  everything. No setting changes how often the game asks. Two more starts (7037 and 6770 samples, with the server's waits)
  give 37% for the Blueprints and their traces; the walk is 17-20% in nine more.
- It also sleeps 12-16% of the time, half of it for tick tasks. The console's main thread sleeps more: 24-34% in run 4's level
  (458-482 s, at 19-26 a second, so below that run's limit of 30), and waits for a core 4-8%. What it sleeps for isn't known.
- **Only on the PC:** GetCursorPos is 9% of the time (6% with the server's waits), since the X server answers it. The PS4 uses
  the null driver, so there it is a read of shared memory. The game asks about 7 times a frame. Slate's 14% is therefore too
  high for the PS4.
- With the server's waits instead of the in-process ones, SetEvent, waits and ResetEvent are a quarter of the main
  thread's time on the PC (27%, 28%). A profile from a PC without them says nothing about the PS4.
- **What looked like 1% of garbage collection isn't.** It is there in every frame: gc.LowMemory.MemoryThresholdMB above 0 (400
  in our Engine.ini) makes the engine ask for the free memory each frame (QueryMemoryResourceNotification and
  GetProcessMemoryInfo, 1.1-1.2% of the time here). On the PC that is a server call and /proc/self/status. On the PS4 the wait
  is in-process and the second call fills in nothing, so it should cost next to nothing there (read in the source, not
  measured). It stays: it is what makes the engine collect sooner when memory runs out.
- A collection itself is short: with one every 8 s, no frame was mostly collection while the PC was quiet (over 2.2 usual
  frames, about 35 ms, would have been seen). Our gc.TimeBetweenPurgingPendingKillObjects=45 is more often than Unreal's 60.
- **Run 5 does have pauses in the level**: 6 of the 14 lines from 324 to 454 s have a frame over 100 ms (131, 190, 115, 358, 342,
  184), one more has 97; the others' longest are 45-64 ms. What they are isn't known; the log has a figure for each 10 s only. The
  "longest frame" with a thread profile beside it would tell.

**The variables**, new against old, in the running game. Work = the main thread's work a frame measured against
the Blueprints' work, which none of them touches: other programs on the PC move the frame time by a factor of five, but not this
ratio. Old against old, ten times: -2.1 to +4.6% (each +-4 to 5), together +0.2% (+-1.3).

| variable | work | |
|---|---|---|
| Slate.EnableGlobalInvalidation=1 | **-1.9% (+-1.0)** | ten comparisons, four and six on two rigs; -2.2% (+-1.6) and -1.7% (+-1.3); Slate's part fell in each |
| tick.AllowBatchedTicks=1 | 0.0, -0.4% (+-4 to 5) | |
| tick.IdleTaskWorkMS=1 / -1 | +1.8 / +0.5% (+-5) | -1 only moves time from the queue to the wait |
| a.ParallelAnimEvaluation=0 | +1.9, -1.7% (+-4 to 5) | |
| tick.DoAsyncEndOfFrameTasks=1 | +0.4% (+-4) | |
| tick.AllowAsyncTickDispatch=1 with ...Cleanup=1 | +0.2% (+-4) | |
| p.DeferCharacterMeshMovement=1 | +0.6% (+-4) | |
| r.RenderCommandFenceBundling=0 | +0.9% (+-4) | |
| r.RenderCommandPipeMode 2 (as it is) against 1 | -0.6% (+-4) | flipped in memory, the value the engine keeps |
| Slate.EnableCursorQueries=0 | +1.3% (+-4) | |
| p.ClothPhysics=0 | -2.1% (+-4) | would change the picture |
| p.MaxChildrenInLeaf=2, 12 against 5 | none | by restart, nine starts; the walk against the Blueprints' code: 0.95-1.20 with 5, 0.95-1.10 with 12, 1.09-1.19 with 2 |

- An effect under about 4% can't be seen here, except for the one that was repeated. The values were written into the game's
  memory, which leaves out what the engine does when a variable changes. That one takes effect at once shows in the split only for
  IdleTaskWorkMS=-1 and the invalidation; for the others it is assumed.
- **Global invalidation works from Engine.ini** (read back as on in the level). If the share holds on the PS4, 0.5 ms
  of 27-30 (reckoned), under one frame a second. It touches only how the menus and the HUD are drawn: no physics, AI, controls, saves
  or speed. **The picture was checked** with software Vulkan, one walk with it and one without, 70 pictures each: warning,
  settings and its pages, the Play page with a switch pressed, the level's key hints, the subtitles that write themselves, the
  low-fps notice, flashlight, pause menu, back and again. The same but for the snowflakes, the seed and the timing; nothing stayed
  as it was. Not looked at: picking up items, dying, achievements, the leaderboard. It is in Engine.ini but **off**: too small
  a gain for a text that might stay.
- **The game writes Engine.ini anew at its first start and keeps none of the comments**, so a switched-off line is gone on the
  console. Switch it on in the PC's copy and send that, or add the line under [SystemSettings] on the console.
- Not tried: tick.AllowConcurrentTickQueue has no usable result (6 pairs, +-18%) and may change the order of ticks, so it
  stays off. Left alone since they are best as they are: r.OneFrameThreadLag=1, a.URO.Enable=1, the parallel animation
  switches. TaskGraph.UseBackgroundThreads is a cheat variable, an ini can't set it. **The audio's variables (au.*) were not
  measured at all**; AudioMixerRender takes 30-40% of a core in run 4's level, but beside the main thread, not on it.
- **Worker threads: undecided.** -corelimit/-foregroundworkers 5/2, 4/2 and 7/3 were started twice each on 4 CPUs. The
  PC's other work made the same setting (7/3) run at 22 and at 61 a second, so the six starts say nothing. 5/2 stays: it
  was chosen against starvation (v01.53), and nothing speaks against it.

**The picture's scale** (GameViewport=55). Counted from a logged frame range on the PC, menus among it: 86% of the compute groups with a
known image size and 73% of the pixels drawn follow the scale; the rest is the 1920x1080 output, shadows and fixed volumes.
(Not counted again.) From run 5's GPU times, between "80% follows" and "all of it" (**reckoned, not measured**):

| scale | level (now 7.4-9.9 ms) | the scene at 192-252 s (now 11.8-12.6 ms) |
|---|---|---|
| 60 | 8.5-12 ms | 14.5-15 ms |
| 67 | 10-15 ms | 17.5-19 ms |
| 75 | 12.5-18 ms | 21-23 ms |

About 60 is the most that keeps the GPU clearly under 16.7 ms everywhere. 67 is enough for the level but would take that scene
from 59 a second to under 60. What costs with it: the full-screen compute passes (lighting, SSGI, temporal AA) and the base pass.
The file stays at 55: a higher scale gives no frame rate, needs larger render targets while 256 MiB allocations already
fail, and the CPU shares the memory's bandwidth with the GPU (its cost for the main thread is unknown).

**Pacing.** With VSync and ~27 ms of work a frame is shown for one refresh or for two. Run 5, 10 s in the level (324-454 s, without the line at
434 s): 46-168 frames under 25 ms, 205-269 under 42 ms, 1-30 longer. The average is above 30, the motion uneven. No setting makes 37 a
second even at 60 Hz. The choices are this, or an even 30: rhi.SyncInterval=2 in Engine.ini, FrameRateLimit=30 in
GameUserSettings.ini and dxgi.maxFrameRate = 30 in the profile, which run 4 held at 29.9 in the menus and before the level, but not in it
(19-27). It isn't set, as more frames were asked for.

**Files.** Engine.ini has new comments and the switched-off line, no value changed; GameUserSettings.ini is the same byte for byte.
granny-win64-shipping.exe.ini needs nothing from here.

**So 60 a second is not in the engine's settings.** At 27-30 ms a frame the main thread would need 40% less. What is left is
making the same work cheaper: the exe's own code can't be changed, Wine's, DXVK's and the driver's share can.

## v01.59: names that aren't found (2026-12-26, untested on a console)

User: Library > Windows components says "could not resolve host" (v01.57, Pro .137, a session of 57 s). Cause not found: the
resolver's error went to boot-trace.log only, and Windows' background processes, started seconds later, put their own file in
the desktop's place (boot-trace.log, then -prev). The same resolver had found GitHub there on 2026-12-12 (DXVK 3.2.1) and
other apps' names until 2026-12-20; the PC finds all of the components' hosts at the same router.

What changed, whichever it was:
- **ps4-kit, runtime/ps4_net.cpp**: libSceNet's memory pool was asked for once; refused then, no name was found until the app closed.
  Now each lookup tries again. When libSceNet has no answer, the console's DNS servers and its router are asked directly over UDP
  (runtime/ps4_dns.h; port/ps4_ifaddrs.c's ps4_net_dns_servers names them, from sceNetCtl, as they are at that moment). For
  programs too (ws2_32's getaddrinfo). A server that answers "no such name" or 0.0.0.0 (a blocked name) is believed.
- **shell/webget.cpp**: what the desktop itself downloads asks 1.1.1.1 and 8.8.8.8 as the last way, for each host of a redirect
  (CURLOPT_RESOLVE; the certificate is checked as ever). Off: WINEPS4_PUBLIC_DNS=0, Settings > Diagnostics.
- **The reason**: ps4_net_why. On the page ("The PS4 could not find <host> (the PS4's resolver: 0x8041....; asked directly: ...)"), and in
  wine.log as "shell: download: <host> not found (...)" and, for programs, "wineps4: <host> not found (...)", 30 at most each.

Tests: ps4-kit/tests/dns/dns_test.cpp (servers that are silent, refuse, lie, answer late; 300000 broken answers under the sanitizers),
tests/webget-lost.cpp (a real download from GitHub with a DNS that finds nothing, or takes 22 s), updates-net.

Look for on the console: those two lines, and "wineps4: network settings: gateway ..., DNS ...". All of "not reachable" or "no answer": the
network, not WinePS4.

**"DirectX 12 is not supported on your system"** (a user's Granny Remake): Unreal Engine 5 without -d3d11. v01.57 and later add it by
themselves (port/ps4_engine.c); v01.51, the newest release, doesn't and has no launch options (v01.53).

## v01.60: memory the PS4 refuses a program (2026-12-26; games got no window, see v01.61)

v01.59's first run on the Pro (.137), the first of anything from v01.58 on: at 15.57 s wineboot could not load shell32.dll, at 15.60 s
explorer could not load ole32.dll, and both ended: "backing ... (5 pages, direct) failed: 0x8002000d" (EACCES), 3.6 GiB free. Granny
Remake, started 200 s later without a Windows desktop, was refused nothing, but wrote "user_callback_handler ignoring exception
c0000005" 1694 times in 95 s and ended with a stack overflow. Neither line is in any of the 18 kept logs of v01.51 to v01.57.

- **Why it ended there**: freed pages are taken from the end of a list, and a refused run went back to that end. The same pages came
  at each try, so one refusal was the end of all memory. port/ps4_wine_vm.c's map_direct tries a refused run in halves, sets a page
  aside that is refused by itself, and goes on with others (4096 pages at most; given back at the end). tests/vm-trim.c, test_refused.
- **Why the PS4 refused them: not known.** Pages of the program's own, in one chunk by the list's edges. EACCES was seen before for a run
  past its chunk's end (v00.46) and for another process's memory (v00.69). What had changed is where chunks come from
  (Memory from many pieces: the pool's end), so that is off again, WINEPS4_VM_PIECES=1 brings it back. Against it: Granny's
  chunks came from there too. If the new line "backing ... at 0x... refused" shows up with it off, it was something else.
- **Granny's exceptions**: where they were wasn't logged. ntdll's user_callback_handler now says the address, the DLL and what was
  accessed for the first 16, then every 1000th.
- The name lookup worked there (the updates were checked), with "DNS none none" from sceNetCtl: the console names no DNS server, which
  may be what v01.57's "could not resolve host" was.

## v01.61: games that run and are never seen (2026-12-26)

v01.60 on the Pro (.137): Granny Remake ran (it is in the task list) and got no window. The desktop drew 0 to 2 frames per 10 s.

- **Cause: v01.58's hot functions first.** Windows code enters Wine through a pointer in the page every process shares (0x7ffe1000), so
  __wine_syscall_dispatcher must be at one address in wineps4.bin and wineps4-lite.bin. The driver's hot functions, put before
  everything else, are only in the first: 0x6018fb78 there, 0x600322c8 in the other. Each process writes its own address as it
  starts. A game (the whole image) starts, and explorer (the lite one) jumps into the middle of something: its first bad address
  was 0x6018fb7d, then address 0 in every window callback, and its stack ran out. wine.log said it each time: "syscall dispatcher
  0x6018fb78 here, 0x600322c8 in the shared page". The line is in no log up to v01.57.
- It explains v01.59's 1694 "ignoring exception c0000005" in Granny too: there explorer was the one that started second. The memory
  the PS4 refused in v01.59 is something else; v01.60 had none of it with Memory from many pieces off.
- **Fix**: app/CMakeLists.txt puts signal_x86_64.c's assembler functions first in both images, then the hot ones. app/package.sh compares
  the two addresses and makes no package when they differ.
- WINEPS4_LITE=0 (one image for every process) avoids it on v01.58 to v01.60.
- Confirmed on the Pro (.137, 2026-12-26): Granny Remake's window is there, 16 to 59 frames a second in the first 90 s, no "ignoring exception",
  no memory refused.
- app/package.sh takes the building PC's name out of the packaged registry.

### Graphics settings for Unreal Engine games

- port/ps4_engine.c writes them into the user's UserEngine.ini ([SystemSettings]), which every Unreal Engine 4 and 5 game reads after its
  own settings and before Saved/Config/Windows/Engine.ini, so a file of a game's own still goes over it. Shipping builds take no -ini:
  arguments; the one file is written again at each game's start, for that game's switch.
- Both engines: r.BloomQuality=0, r.DistanceFieldAO=0, shadow maps of 1024, r.Streaming.LimitPoolSizeToVRAM=1. Unreal Engine 5 also: Lumen's
  light and reflections off, r.SecondaryScreenPercentage.GameViewport=67. They go over the game's own graphics menu.
- On the PC (software Vulkan), Granny Remake 5.6.1 with no saved settings and nothing copied reached its first screen with the switch on and off.
  Read from the running game: on, distance field AO 0, both Lumen switches 0, CSM shadow maps 1024, the pool limit 1, the secondary
  screen percentage 67; off, 1, 1, 2048, 0 and 0. r.BloomQuality and r.Shadow.MaxResolution could not be read there.
- Both runs then ended after Continue, at the menu's 3D scene: several threads, reading address 8, in code that is in no library loaded
  at 80 s (likely a shader compiled by the software driver; not proven). 13 runs with ps4-setup's Engine.ini didn't. So nothing past the first
  screen is tested for a game without files of its own.
- Not in it: Granny's geometry shader settings (r.PostProcessing.PreferCompute and its like); they were measured with one game only.
- The last line has the text's checksum. A file with another text, or none of that line, is the user's own and is left alone (wine.log
  says so). v01.57 to v01.60's text is known and replaced.
- Off: Settings > Diagnostics > Graphics settings for Unreal Engine games (WINEPS4_ENGINE_GRAPHICS=0), or on the game's page.

## v01.62: light mode, installers' eighth process, the windows' order (2026-12-26, untested on the console)

From a v01.61 session on the Pro (.137): Steam installed Bully with its DirectX and Visual C++, then started it.

- **What runs beside a game.** Outside the 7 (the system's memory, about 0% CPU): services, winedevice, rpcss, one or two steamservice.
  Among the 7: explorer (47 MiB), steam.exe (108 MiB flexible, 1-2%), steamwebhelper.exe (240-390 MiB flexible, about 1 GiB of direct
  memory). Bully played with 546 MiB free, the largest run 58, while the web window was still there: the wait of v01.27 only
  held one that started again, nothing ended the first.
- **Steam's window started 51 times in 9 minutes** (2096-2618 s), and never came up. The desktop put any program outside the 7 while the
  largest run of direct memory, less 256 MiB, was under 384 MiB: 570 MiB then, with 1969 free in all. Outside, a program may back 57 MiB, and
  libcef.dll is 212. A game would have gone there as well. Now the total counts, and a game or a web window never goes outside for memory.
- **The Visual C++ setup installed nothing.** vcredist, its second stage and msiexec, with explorer, Steam, its window and a conhost: 7. The
  32-bit msiexec was the 8th, refused (0x80aa0008); "RemoveExistingProducts returned 8", and vcredist still ended with 0, so Steam
  takes it for installed. Now the web window gives its place and the start is tried again. conhost may go outside with 160 MiB of the
  pool left (256 before). DXSETUP ended with 1: done, a restart asked for.
- **Light mode** (port/include/ps4_light.h the rules, port/ps4_spawn_desk.c, ntdll's ps4_web_helper_wait). The web window ends when a
  game (ps4_is_game_image, 4 s old) has shown a frame, when a game starts with little memory left, or when the 7 are taken. The one Steam starts
  in its place gets WINEPS4_WEB_HOLD=1 and waits before any DLL, outside the 7 if the pool has room. The desktop ends it when the game
  is over, or 486 MiB flexible, 1412 MiB direct and two places are free, or after 180 s; Steam then starts one that goes on. That Steam
  does so after an end was seen 55 times in this log. Only Steam's and Epic's, not a game's own web views. Off: WINEPS4_LIGHT_MODE=0.
- **The main thread first** by itself for 64-bit games in light mode. In Granny it stood ready with no core 0-2.9 ms of 27-39 ms a frame
  (v01.61's frame reports), so 8% is the most there is to gain. SwitchToThread and Sleep(0) on it step back to the others' priority for
  the yield. Not for 32-bit games: their yields don't come through ntdll's Unix side. The gain isn't measured.
- **The windows' order.** The desktop drew the last window shown or activated on top. win32u doesn't change wineserver's order when a window
  is activated (a PC's window manager does), so there the old one stayed on top and got the clicks: tests/zorder.c under Wine's null
  driver shows it. Now wineps4.drv raises the activated window in wineserver too, its dialogs over it, and the desktop draws in wineserver's
  order (ps4_server_zorder). Off: WINEPS4_WINDOW_ORDER=0.
- Not changed: Windows' services keep running. They use memory a game can't have and no CPU to speak of, and programs need them.
- Tests: tests/light.c (that log's figures, and the functions with a table of processes), tests/priority.c, tests/display.cpp, tests/zorder.c.
- **To look for in the log**: "light mode: X is the game", "steamwebhelper.exe ... ended: a game runs", "(process N) waits", "the window that
  waited ... ends: there is room". Not known: whether Steam leaves a waiting one alone for a whole game.

## v01.63: an installer stood still at 100 MiB (2026-12-26, untested on the console)

v01.62 on the Pro (.137): Bully's DXSETUP again. At 228 s its next step (infinst.exe) started, and from then on Steam, its window and the
setup did nothing for 220 s, until the log ends. The desktop went on drawing.

- **Flexible memory.** 204 MiB free at 220 s; steamwebhelper.exe grew from 197 to 389 MiB, infinst.exe took 69: 102 MiB, then 100 in every line
  after. The guard ends the window under 96, so it never did. In earlier logs the figure fell past 96 between two looks (64 to 94), and the
  window was ended. That the PS4 makes a page fault wait there is what fits; it isn't proven.
- The window was back too early: 570 MiB were free beside the setup, 486 were asked for.
- **Now** (port/include/ps4_light.h): the guard ends a launcher's window under 128 MiB (other web helpers: 96 as before); a program or a
  game that starts with less than 208 free has the window ended first; and a held one goes on with 598 free, not 486. tests/light.c has the
  figures. Not known: whether a window that already stands in a page fault can be ended.
- The v01.61 run before it stops at 164 s in the same setup, with no line about an end. Why isn't known: 1648 MiB direct were free.
- "The data for the following application is corrupted" (CE-42262-6) in the PS4's history that day is for SSFH00001 and SSFH00002, another
  project's packages, 1.5 and 2.5 minutes after that run's log ends. The installed WinePS4 was read back whole: the same as the package.

## v01.64: the PS4 stood with WinePS4, and closing it didn't end (2026-12-26, seen running on the PS4)

v01.63 on the Pro (.137): Steam couldn't be clicked or closed 97 s after the start, DXSETUP stood, then the whole PS4. hang.log this time.

- **The PS4's own memory, not the app's** (the section above, v01.63, blames the wrong one: 150 MiB of it were free and a new page came
  in 0 ms). The processes outside the 7 share theirs with the PS4's own programs. DXSETUP's first thread slept in the kernel's pflt1 for 97 s, all 86 of
  steamwebhelper.exe's were stopped (being ended). That pool had 120 MiB in every line from 97 s on; 104 in v01.62's freeze; never under 162 in
  v01.61's session, where the same installer went through. What pflt1 is isn't known by name; the figures are what points there.
- **v01.62 did it**: conhost.exe was let outside with 160 MiB free, 256 before. One there takes 100-134.
- **Now** a program starts outside with 320 MiB free (none with less), Wine's memory there stops at 160, and under 144 for 2 s one helper ends every
  3 s: a waiting window, conhost, Steam's service, others; never services, winedevice, rpcss (pool_guard).
- **End task stood**: sceSystemServiceKillLocalProcess waits until the process is gone. The desktop's loop called it (OPTIONS + the touch pad's button)
  and slept in IpmWEf0. Four threads make the call now (end_process), nobody waits for them.
- **Closing**: the ones outside the 7 are killed first, which gives the PS4 its memory back, so a program that waits for a page can end; then the
  rest, 10 s at most (3 before). A start that stands no longer holds the lock for ever. Closed from the PS4's own menu, the PS4 ends the programs in its
  order: what helps there is the pool's limit alone.
- Tests: tests/end.c (the system's call never comes back), tests/light.c (the pool's figures).
- On the Pro, 11 minutes with no freeze: Steam and Bully's DirectX (all steps), Bully 23-30 fps, quit from the quick menu, Steam ended in Task Manager,
  Far Cry 2 55-77 fps. The pool outside the 7 never under 183 MiB. The log stops during Far Cry 2 without closing lines: closed from the PS4's menu or a
  crash, not known; the PS4 answered afterwards. Power > Exit not tried yet. The desktop shows nothing for a minute while DirectX installs.

## v01.65: the whole code audited: the desktop's share of the CPU, a server crash, games' own DLLs, the Library (2026-12-31, untested on the console)

Asked for: "wine main thread is taking all juice from games", many bugs, more games, a better Library. Two audits (speed, stability) of 17 areas
over the logs of v00.89 to v01.64 and the open issues, each finding given to a second reader to refute; then a review of the changes the same way
(16 faults of this version's own, and 3 of those fixes', all fixed before it was packaged; "The review" below).

### Where the CPU went
In the logs the thread called "wine main thread" is the desktop's own, not the game's. A game's main thread is 83-93 % the game's own code.
- **Every line in wine.log drew the whole desktop again**, under a full-screen game too. Now only with a Terminal window open.
- The same game frame was copied to the screen again and again (`perf.same`), and cursor and title messages, a toast and a window that was told
  its own place again (PS4_DISPLAY_WINDOW) drew the whole scene. A toast is a sprite over the game's frame now.
- With the screen area under 100 %, scaling took about a core at 30 fps: 25.5 -> 3.7 ms a frame on the PC (tests/areascale.cpp).
- **A stick that moves** made 43 % of wineserver's requests in GTA IV: hidclass and ntoskrnl made three events per report. They keep theirs now
  (WINEPS4_KEVENT_POOL), and changes under 1 % of the way go out 10 times a second (WINEPS4_PAD_EXACT=1: all).
- DirectInput asked the server twice a frame and twice per report (WINEPS4_DINPUT_POLL), PeekMessage gave its core away each time it found nothing
  (WINEPS4_PEEK_YIELD), OpenGL frames were turned a row at a time by the CPU (WINEPS4_GL_PACK_INVERT).
- SetThreadPriority had no effect on a 32-bit program's first thread (WINEPS4_FIRST_PRIORITY), and DXVK's thread for the shaders a game waits for
  ran at the lowest one (WINEPS4_SHADER_FIRST).
- What it gives in frames a second isn't known: nothing here was measured on a console. Nothing found explains Bully at 5-10 fps on a base PS4.
  GTA IV at 2-5 fps in two logs was RADV_PS4_TRACE=1, a diagnostic switch left on.

### Crashes and freezes
- **wineserver used freed memory**, and the app closed: send_thread_wakeup ended a thread whose pipe was closed (its process killed) while its
  caller walked the wait queue, the pipe's reads or the job that this freed. crash-prev.log of v01.57 is this one. The end waits for the main loop
  now (server/thread.c, kill_dead_thread; server/completion.c as well). With the address sanitizer on the PC: job, message queue, pipe, pipe with
  a completion port and timer each ended v01.64's server; now all five run on, and 25 of 25 hard kills.
- **The desktop stood while the PS4 started or ended a program** (up to 15 s): a thread of its own starts them (WINEPS4_ASYNC_START), and the last
  direct call that ends one goes to the enders.
- The desktop's own crash ended in SIGSYS and the PS4's crash report, over a minute of a dead screen. It closes by the system's hand now
  (WINEPS4_CRASH_EXIT). Not tried: it needs a crash on the console.
- #29, #34 (signal 11 at 0xfffff): Wine's tables found no memory at a program's start and nobody looked. It says so now, with the figures, and the
  program ends with 0xc0000017. Why the memory was refused on that Pro isn't known.
- avicap32 called into a library that isn't built in: 16 faults per game in the logs, after which real ones were no longer reported.

### Memory
- The desktop's heap took 384 MiB at once; the most it ever used is 134. 192 now, more in pieces of 64 while 16 MiB stay free. Empty pieces go back (nothing ever called
  ps4_heap_trim: WINEPS4_HEAP_TRIM).
- Before a program is told there is no memory, it gets half of the 256 MiB kept for the graphics (WINEPS4_DIRECT_LAST_MB). tests/gpu-pieces.c with
  the settings the app ships with: 150-340 requests of programs refused a run before, 0 in 8 seeds now.

### Games
- **A game's settings did nothing when Steam or a launcher started it**: they reached the PS4's side of the process, not its Windows environment
  (WINEPS4_CHILD_ENV). DXVK drops all of DXVK_CONFIG from 260 characters on: a long one goes to a file (profiles/<exe>.dxvk.conf).
- **DLLs beside a game** (WINEPS4_GAME_DLLS): a mod's dinput8, dinput, version, winmm, winhttp, dsound, ddraw, opengl32, and the Visual C++ runtimes
  the game brings, when they are of the exe's machine type and, for the mods' names, not Microsoft's. The game page's and winecfg's choices go first.
- Known needs (WINEPS4_GAME_FIXES): The Saboteur 4 cores, NFS Underground 2 one, Black Ops II late frees, Shadow of War no amd_ags.
- #76, #67 (GTA IV closes in the first mission; v01.51 plays): no cause proven. Ask for the toast's exact words, wine.log and gpu-hang.txt. Tests for
  a player, one at a time: RADV_PS4_HANG_END=10, RADV_PS4_RASTER=0, RADV_PS4_MAX_VGPRS=256, WINEPS4_PHYS_MB=2048, WINEPS4_VM_TRIM_MB=0.
- #71 (The Amazing Spider-Man): addresses under 4 GiB run out with memory still free; "no room for ... below 4 GiB" says so now.

### The Library
- Tiles, frame, pictures and pages move (WINEPS4_LIBRARY_MOTION); the chosen game's artwork lies behind them.
- Covers from the internet (shell/coverart.cpp, artmatch.h): Steam's store by title or number, then Wikipedia, only a title that matches (a
  Definitive or Enhanced Edition is another game: Mafia got the remake's box); only while no program runs; covers/auto/. A game whose request
  fails goes to the end of the queue. WINEPS4_LIBRARY_ONLINE=0 asks for nothing.

### What the logs say more
launcher.log is written before the start too; start.log has the desktop's steps up to the first picture, and a start without one is kept as
start-failed.log; crash.log, hang.log and gpu-hang.txt name the version, program and time (three versions' folders held the same old hang.log).
The GPU driver tells its raster setup, register limit and hang limit, and each longest submission from half a second on (patches/mesa-ps4-log.patch,
outside the shader cache's identity: no shader is made again for this version).

### The review: faults of the changes themselves, found before the package
- Opening the Library with its animations off, and the desktop as the start screen, read through an empty list and closed the app; with them off
  the picture was also one press behind. draw_library steps before it draws now (tests/libraryview.cpp draws in that order).
- A program's process that crashed before program_main took itself for the desktop and closed everything (ps4_desktop_process).
- "DLLs beside a game" off on a game's page did nothing when a launcher from the same kind of folder started it (drop_found_dlls).
- Power > Exit while a program is still being started waits for that start and ends it.
- One game Wikipedia couldn't answer for held up every cover after it; a full disk marked games as "nothing found" for two weeks.
- A toast over a game drew a dark strip at the screen's left edge; the controller's icon came a minute late; the frame counter chosen for a
  launcher was lost in its game; "7 processes" was reported as "Windows is still being set up".
- Of the fixes: DirectInput's look at the queue with an empty mask could turn for ever in win32u's wait_message, with another thread's input in
  front of a cursor message (no wait at all then); a photo there was no memory for left its frame and file behind (tests/picture.cpp); a search
  for a background alone stopped the one for a cover for two weeks.

### Looked at and left
RADV's memory budget (DXVK doesn't evict on an integrated GPU), 32-bit games' main thread before the others (it may hold DXVK's thread up),
flexible memory as a second source (froze earlier versions), the driver's defaults for GTA IV without a log that asks for it.

## v01.66 (in work: source only, no package yet)

From v01.65's log of the Pro (.137), 2027-01-01 (logs/v01.65-137): GTA IV 5 minutes, quit from the quick menu; Steam; Bully.

- **Steam installed Bully's DirectX at every start (111 s here, 100-260 s in older logs).** DXSETUP ended with 1 ("need restart") each time, so Steam
  never noted it as done. Its log: everything installed, only its own empty folder in Temp couldn't be removed.
  - UFS leaves a deleted file's record in the folder with inode 0 where it was the first of its 512 bytes. FreeBSD's readdir skips these, the one
    in the PS4's toolchain doesn't. wineserver took the folder for not empty. Small folders have no such records: those were removed.
  - The same records made CREATE_NEW of a file just deleted fail with "exists", and could list a file twice.
  - Fixed in server/fd.c (is_dir_empty) and ntdll's file.c (find_file_in_dir, the listing). Inode 0 alone isn't enough: ps4_netfs gives 0 for
    every file, so the name is looked for too.
  - Shown on Linux with such records added (tests/deadentries.sh): v01.65's Wine ends DXSETUP with 1 and the same line in its log, the fixed one
    with 0. Not seen on the PS4 yet.
- **Files had the same fault** (found in the review before the push): a folder with such a record couldn't be copied or deleted for good ("Could not
  read ..."), nor the Recycle Bin emptied, and the deleted file stayed in the list. shell/fileops.cpp names_in() lists a folder for all of these now;
  so do "Remove WinePS4's files" and the look for a program's path in other capitals, which could stop at the deleted name. tests/fileops.sh: the
  old code fails it.
- tests/fastsync.c "twice" stood still on a busy PC: a thread that came 20 ms late was taken for one left asleep, and the extra SetEvent put the
  rounds out of step. It waits 2 s now, gives no extra one, and ends after 50 s.
- GTA IV: 30-60 frames a second in the game, the GPU busy 29-45% of the time, the desktop and wineserver 2-3% of the CPU (v01.57: 5%). Whether it is
  faster or slower than v01.57/v01.61 isn't settled: other scenes.
- The log ends at 540 s, 4 s after Bully.exe started, with no closing line, crash.log or hang.log, and no entry in the PS4's error history. Not known
  whether it was closed from the PS menu.
