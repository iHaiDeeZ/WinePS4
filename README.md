<p align="center">
  <img src="docs/images/banner.png" alt="WinePS4, Windows programs on the PS4" width="100%">
</p>

<p align="center">
  <a href="https://github.com/iHaiDeeZ/WinePS4/releases/latest"><img alt="Latest release" src="https://img.shields.io/github/v/release/iHaiDeeZ/WinePS4?label=release&color=f2f5fb"></a>
  <img alt="PS4 homebrew" src="https://img.shields.io/badge/PS4-homebrew-1f5fd6">
  <img alt="Wine 11" src="https://img.shields.io/badge/Wine-11.0-8e1838">
  <a href="LICENSE"><img alt="LGPL-2.1" src="https://img.shields.io/badge/license-LGPL--2.1-41b0ff"></a>
</p>

<h3 align="center">Windows programs on the PS4.</h3>

<p align="center">
  <a href="https://github.com/iHaiDeeZ/WinePS4/releases/latest"><b>⬇ Get the latest release</b></a> ·
  <a href="#getting-started">Getting started</a> ·
  <a href="#controls">Controls</a> ·
  <a href="#the-desktop">The desktop</a> ·
  <a href="#settings">Settings</a> ·
  <a href="#faq">FAQ</a> ·
  <a href="CREDITS.md">Credits</a>
</p>

---

## Overview

WinePS4 brings [Wine](https://www.winehq.org) 11 to jailbroken PS4 consoles as a native app: no Linux, no virtual
machine. Windows programs run on the PS4's own CPU, their windows are drawn by WinePS4's desktop, and their
Direct3D goes through [DXVK](https://github.com/doitsujin/dxvk) to Vulkan on Mesa's RADV driver, ported to the PS4's
GPU.

It installs as an app on the home screen and opens in a **Library** of your games, beside a desktop of its own:
windows, a taskbar, a Start menu and your files. Steam signs in and downloads games there, and DRM-free PC games run
from your files. GTA IV and Bully: Scholarship Edition play.

WinePS4 is early work. Steam and some games run, many programs don't yet, and the PS4's limits show: an app gets
seven processes and about 1 GiB of memory for all of them (see [Good to know](#good-to-know)).

You bring your own programs: no Windows files, programs or games are in this repository or its releases. Wine's own
DLLs stand in for Windows'.

## Highlights

**Wine on the PS4**
- Wine 11.0 itself, with the PS4 changes in one patch (or as commits: the [ps4 branch of iHaiDeeZ/wine](https://github.com/iHaiDeeZ/wine/tree/ps4)): 64-bit programs, and 32-bit ones through WoW64 (large
  address aware by default, as under Proton).
- Windows' services and helpers start outside the PS4's seven processes for the app, which stay for programs and
  games.
- Sound from every program, mixed into the PS4's audio out, and the network, with Mozilla's root certificates.
- HTTPS for Windows programs (Schannel on OpenSSL), .NET programs and XNA games (Wine Mono), and web pages inside
  programs (wine-gecko).

**Games**
- Direct3D 8, 9, 10 and 11 through DXVK 3.1.1, on Vulkan through Mesa's RADV on the PS4's GPU. GTA IV plays at
  37-60 fps, Bully: Scholarship Edition at its own 30 fps, Iron Snout at 60 fps.
- **Fast 32-bit games**: Windows' events and locks live in shared memory and programs handle them themselves (as
  Proton's ntsync), DXVK's calls are sent in batches, and a full-screen game's frame is copied straight to the screen.
- **Videos and cutscenes** through Media Foundation and DirectShow, decoded by FFmpeg, and sound for XAudio2 and XACT
  games (FAudio), with their streamed music read ahead from the disk.
- A full-screen game covers the taskbar. The display is 1920 x 1080 at 60 Hz, made smaller for TVs that cut its
  edges.
- **The DualShock 4 in games**: up to four controllers reach games as Xbox controllers (XInput, DirectInput), by
  themselves when a game reads them. Games without controller support get it as keys and the mouse. A controller that
  drops out for a moment comes back by itself.
- **The mouse in games**: a game that hides or locks the cursor gets the mouse's movement as on a PC, so the camera
  turns past the screen's edge. Programs' own cursors are shown.
- A frame counter for every program: frames a second and the time of each, in a corner of the screen (the quick menu, or
  Settings > Apps).

**The Library and the quick menu**
- **The Library**: your Steam games and programs as a grid of covers (Steam's own pictures, yours, or from v01.65 on
  found on the internet, with the chosen game's artwork behind them), the screen WinePS4 opens on. Cross starts a game.
  Triangle opens its menu and **its own settings**: Windows version,
  processor cores, DXVK or Wine's Direct3D, a frame cap, vertical sync and more.
- **Start without Steam**: a Steam game you own and installed on the console can start without the Steam client
  (gbe_fork's Steam API), which leaves the PS4's processes and memory to the game.
- **The quick menu**: **touch pad + L1 + R1**, in any game. Quit the game, give it the controller or take it back,
  type into it, go to the Library, show the frame counter, restart WinePS4 or exit.

**Steam**
- Start > Steam installs it from its own installer, then starts it. It signs in, and its store and library open in
  its own windows, where games download and install.
- Its web views run in one process, at a lower priority than games, and its helpers that only take processes are
  left out. While a game runs, Steam's web window waits instead of taking memory, and comes back when the game ends.

**A desktop made for the PS4**
- Windows 11's look, drawn by WinePS4 (no Microsoft artwork): a taskbar, the Start menu, desktop icons and shortcuts,
  and windows you move, resize and maximize.
- Files: the console's storage, USB drives and the C: drive, with copy, move, rename, search, a Recycle Bin and
  properties. Programs and installers (`.exe`, `.msi`, `.bat`) run from there.
- Notepad, a hex editor, a Terminal with every program's output, and Task Manager.
- Dark and light themes, nine wallpapers of WinePS4's own, or your photo.

**Controls**
- The DualShock 4 is the mouse on the desktop: the left stick or the touch pad moves the pointer, Cross clicks,
  Square right-clicks, the right stick scrolls. In a game that reads controllers it's the game's controller; hold
  **L1+L2+R1+R2** to switch.
- The PS4's keyboard opens when you click a text field, Steam's sign-in included, and Triangle types into any
  program.
- A USB keyboard and mouse work as on a PC, with Alt+Tab, the Windows key and Ctrl+Shift+Esc.

**When something goes wrong**
- `wine.log`, a freeze report with where every thread of the app was (`hang.log`), and a trace when a program
  crashes, each with its own switch in Settings > Diagnostics.

## Getting started

**You need:** a jailbroken PS4 with **GoldHEN**, an FTP connection to it, and your own Windows programs. A USB
keyboard helps: without one, programs get the mouse and the text you type on the PS4's keyboard, but no Enter, Esc,
Tab or arrow keys.

1. Download **`WinePS4-vXX.YY.pkg`** from the [releases page](https://github.com/iHaiDeeZ/WinePS4/releases/latest),
   copy it to the PS4 (for example to `/data/pkg` over FTP), install it with GoldHEN's **Package Installer** and
   start **WinePS4** from the home screen.
2. The first start copies Windows' files into `/data/WinePS4/prefix`, which takes about a minute (the Terminal says
   so). A program you start meanwhile starts once Windows is ready. WinePS4 opens in the **Library**; Circle goes to
   the desktop.
3. Copy your programs or their installers to the PS4 over FTP, anywhere under `/data` or onto a USB drive. In
   **Files**, find them and open them: Cross twice, or Square and **Run**. Installers install to the C: drive as on
   a PC, and Settings > Apps lists what's installed. Square on a program: **Add to Library**. Steam games join the
   Library by themselves once installed.
4. **Steam:** download `SteamSetup.exe` from [store.steampowered.com](https://store.steampowered.com) on a PC, copy it
   to **`/data/WinePS4/SteamSetup.exe`**, then open **Start > Steam**. Once Steam is installed, the same pin starts
   it. Click a field to sign in with the PS4's keyboard, or use a USB keyboard.

> **Tip:** right-click a program (Square) in Files, or its button on the taskbar, and choose **Create shortcut on
> the desktop** to keep it on the desktop. Steam's game shortcuts (`.url`) work there too.

**Updating WinePS4:** WinePS4 looks for a newer version by itself, downloads its package to **`/data/pkg`** and tells
you: close WinePS4 and install it with GoldHEN's **Package Installer**, on top of the old one. Your C: drive, programs
and settings stay in `/data/WinePS4`. **Settings > System > Updates** shows where it stands and turns it off
([what it does](#updates)).

**Closing WinePS4:** **Start > Power > Exit to the PS4 menu**, or **Exit to PS4 menu** in the quick menu. It ends
every program first.

## Controls

### DualShock 4

| Button | On the desktop | Over a program's window |
|---|---|---|
| Left stick, touch pad | Move the pointer | Move the pointer |
| Cross, R2 | Click (twice to open) | Left mouse button |
| Square | The right-click menu | Right mouse button |
| Right stick | Scroll | Mouse wheel |
| Triangle | The next desktop window to the front | **The PS4's keyboard: type into the program** |
| R1 / L1 | The next / previous desktop window to the front | The same |
| Circle | Back: closes a dialog, a menu or Start; in Files, up a folder | Nothing |
| D-pad | Steps through a menu's items or a dialog's buttons; the arrow keys in Files, Notepad and the hex editor; scrolls elsewhere | Nothing |
| OPTIONS | The Start menu | The Start menu |
| Touch pad + L1 + R1 | **The quick menu** | **The quick menu**, in games too |
| OPTIONS + touch pad, held a second | Nothing | Close the program in front (again within 10 s: end it) |
| PS button | The PS4's home screen | The PS4's home screen |

Programs' windows are switched with their taskbar buttons (or Alt+Tab on a keyboard). The touch pad moves the
pointer like a laptop's, but doesn't click.

**The PS4's keyboard** opens by itself when you click a text field in a program (a Windows text box, or a field in
Steam's window) or in Notepad, while no USB keyboard is connected (Settings > Bluetooth & devices can turn that
off). Password fields hide what you type. The text goes to the program when you choose Done.

### The controller in games

A game that reads controllers (XInput or DirectInput) gets the DualShock 4 as an **Xbox controller** while its window
is in front, and the desktop shows *Controller: (the game)*. Bring a desktop window, the Start menu or Steam to the
front and the controller is the pointer again. Steam and other launchers keep the pointer.

| DualShock 4 | Xbox controller |
|---|---|
| Cross, Circle, Square, Triangle | A, B, X, Y |
| L1, R1 / L2, R2 | LB, RB / the triggers |
| OPTIONS | Start |
| Touch pad click | Back |
| L3, R3, sticks, D-pad | The same |

**Hold L1+L2+R1+R2 for half a second** to give the controller to the program in front. To take it back for the pointer,
hold them for a whole second with both sticks let go (a game that uses all four at once keeps its controller).
WinePS4 remembers that for the program (Settings > Bluetooth & devices lists it, with **Forget**). A game that has no
controller support gets the controller **as keys and the mouse**: left stick W A S D, right stick the mouse, R2 / L2
the left / right mouse button, R1 / L1 the wheel, Cross Space, Square E, Circle Ctrl, Triangle R, OPTIONS Esc, touch
pad Tab, L3 Shift, R3 V, the D-pad 1 to 4.

After a change the buttons still held do nothing until all of them are let go, so none of them clicks or reaches the
game. While a game has the controller and shows a pointer (a menu that needs a mouse), draw a finger across the **touch
pad** to move the pointer and press Cross to click; any other button or a stick gives the pad back to the game.

Each signed-in PS4 user's controller is another Xbox controller (up to four). Games' rumble reaches the DualShock 4.
Settings > Bluetooth & devices > **Controller** sets who gets it: **Automatic**, always the **Pointer**, or whichever
**Programs** is in front.

### The Library

The screen WinePS4 opens on (Settings > System > **Start screen** can make it the desktop instead). It lists the
Steam games installed on the console, the programs you ran, and those you added (Square on a program in Files or on
the desktop: **Add to Library**), the last played first.

| Button | |
|---|---|
| D-pad, left stick | Choose a game |
| Cross | Start it (a Steam game through Steam, or without Steam when its settings say so) |
| Triangle, Square, OPTIONS | Its menu: Play, Start with or without Steam, **Game settings**, Open file location, Rename, Cover picture (v01.65 on: Cover and background), Remove from Library; and Add a program, Show removed items, Read the list again, Desktop |
| L1 / R1 | The previous / next page |
| Circle | The desktop (Start > Library or the desktop's Library icon brings it back) |

A game's window hides the Library, and when the game ends the Library comes back. Covers come from
`/data/WinePS4/covers/` (named after the game's Steam app id, title or program, `.jpg` or `.png`), a `cover.jpg` next
to the program, or Steam's own library pictures. A game without any picture shows its program's icon.

From v01.65 on, WinePS4 looks on the internet for what a game lacks here, a cover or a background picture: it sends the
game's title (for a Steam game, its number) to Steam's store, and the title to Wikipedia when the cover is missing and
Steam doesn't have the game. It does so only while no program runs, and keeps what it finds in `covers/auto/`. A wrong
cover or background: put your own in `covers/`, which always goes first (a background is named like the cover, with
`-background` at the end). Settings > Diagnostics > **Covers from the internet** turns it off; **Library animations**
there turns the movement off. Both are in the Library's menu too.

**Game settings** (Triangle > Game settings) are a game's own: the Windows version it sees, its processor cores,
DXVK or Wine's Direct3D, DXVK's frame counter, a frame cap, vertical sync, anisotropic filtering, any `dxvk.conf` line,
**DLL overrides** (the game's own copy of a DLL or Wine's: the DLLs next to the game that Wine also has are listed,
others can be added by name; from v01.65 on, WinePS4 by itself takes a mod's `dinput8`, `dinput`, `version`, `winmm`,
`winhttp`, `dsound`, `ddraw` or `opengl32` and the Visual C++ runtimes that lie beside a game), the Diagnostics switches that act in a program, **launch options** (`-windowed`,
`-d3d11`; for a Steam game, when it starts without Steam), and any environment variable. They
apply the next time it starts. For every program at once, **Start > Wine config** opens Wine's own configuration.

**Game settings > Windows components** reads the selected EXE's import and delay-load tables and puts matching
components first. Wine or the game's own folder may already provide them. The list cannot see DLLs requested
at run time or by a different EXE. Cross installs a component in the shared Windows prefix for all programs.
Restart the game after installation. The Library menu also opens the complete component list.

For a missing Visual C++ runtime, choose the matching version. **DLLs only** for 2010, 2012, 2013 and 2015-2022
copies the runtime libraries for both architectures without running the setup program. A launcher that checks
Windows Installer registration may still require full setup. DirectX choices include D3DX, shader compilers
42, 43 and 47, and XACT audio. These are separate from the Direct3D renderer.

**Game settings > Switches > Compute texture uploads** tries a different GPU path for color texture copies.
It is off by default. For a hang during loading, enable it for that program and restart the game.

**Unreal Engine and Unity games** are recognized. An Unreal Engine 4 or 5 game starts on Direct3D 11 and with smaller
thread stacks (version 5 also with fewer worker threads), and a Unity game that would try Direct3D 12 or Vulkan first
starts on Direct3D 11. The game's settings page shows its engine and what it gets. Whatever you set there yourself goes
first, and **What this engine needs here** turns it off for that game. So that Unreal Engine 5 games accept Direct3D 11,
WinePS4 writes one file of its own, `UserEngine.ini` in the Windows user's
`AppData\Local\Unreal Engine\Engine\Config`; a game's own files stay as they are.

**Memory.** The PS4 backs everything a program reserves for its threads' stacks. An Unreal Engine game asks for 11.5 MiB
for each of 25 or more threads and uses little of it. WinePS4 gives those threads 2 MiB each (v01.57); the environment
variable `WINEPS4_THREAD_STACK_KB` in its Game settings sets another size, 1024 at least; a thread that asks for a size
keeps it.

### The quick menu

Press **touch pad + L1 + R1** together, in a game or anywhere else. It opens at the right of the screen, with the game's
cover and name at its top. The same buttons, Circle or OPTIONS close it. The game keeps running behind it, but gets no
buttons while it is open.

- **Resume**
- **Quit game**: Cross twice. The game is asked to close, as with Alt+F4, and ended if it still runs 6 seconds later.
- **Controller**: who has it now, **Game** or **Pointer**. Cross changes it (as L1+L2+R1+R2 does, and it is remembered).
- **Keyboard**: the PS4's keyboard; what you type goes to the game.
- **Library**
- **Frame counter**: **On** or **Off**, at once. It shows how many frames a second the game makes and how long each one
  takes, at the top left. Settings > Apps > **Frame counter** puts it in another corner. A program that draws without
  Direct3D, Vulkan or OpenGL has the changes of its window counted.
- **Restart WinePS4** and **Exit to PS4 menu**: Cross twice.

Settings > System > **Quick menu** changes its buttons (**Change**, then hold the new ones together for 2 seconds),
puts back the default, or turns it off.

### Keyboard and mouse

Keys go to the program with the focus, as on a PC, unless a desktop window, a menu or Start is in front.

| Keys | |
|---|---|
| Alt+Tab, Alt+Shift+Tab | The next / previous program window |
| Windows key | The Start menu |
| Win+E | A new Files window |
| Win+D | Minimize the desktop's own windows |
| Ctrl+Shift+Esc | Task Manager |
| Alt+F4 | Close the desktop window in front |

In **Files**: Enter opens, Backspace or Alt+Left goes back, Alt+Up goes up, F2 renames, F5 refreshes, Delete moves
to the Recycle Bin, Shift+Delete deletes for good (after asking), Ctrl+C / X / V copy, cut and paste, Ctrl+A selects
all, Ctrl+L types a path, Ctrl+F searches, Ctrl+Shift+N makes a folder. **Notepad** saves with Ctrl+S.

Mice work too: left, right and middle click and the wheel. Settings > Bluetooth & devices sets the **mouse speed**, the
**left stick and touch pad speed** and the **pointer size**.

**In games** that hide the cursor or keep it in their window (mouse look), the mouse's movement goes to the game as
on a PC: the camera keeps turning at the screen's edge and the pointer stays in the game. OPTIONS, the Windows key
or Alt+Tab bring the desktop back. Programs' own cursors (a text cursor, a game's pointer) are drawn as they set
them.

## The desktop

| Where | What's there |
|---|---|
| Taskbar | Start, Search (opens Start), Files, Terminal and Settings, then the editors and programs you have open. A program's button brings its window to the front, or minimizes it when it's in front; Square on it gives **Close window**, **Paste text** (types the desktop's copied text into it), **Create shortcut on the desktop**, **End task** and **Task Manager**. The corner shows the keyboard, mouse and controller, and the clock. |
| Start | Pinned: Files, Terminal, Settings, Task Manager, C: drive, Steam, the Library, **Wine config** (Wine's own winecfg: DLL overrides, Windows version, drives, audio), **Registry** (regedit) and **Tests** (the test programs). Your recent programs below. **Power**: **Restart WinePS4** or **Exit to the PS4 menu**, both after ending every program. |
| The desktop | This PS4, Recycle Bin, C: drive and Terminal, then what's in `C:\users\ps4\Desktop`, shortcuts included. |
| Files | The places on the left: This PS4, Quick access (Desktop, Downloads, Documents, Pictures, Music, Videos), the Recycle Bin, Local Disk (C:), the whole PS4 (`/`), USB drives 1 to 8, Data (`/data`) and the PS4's own folders. Drag and drop moves on the same drive and copies to another (Ctrl copies, Shift moves). Square on a file: Run or Open, Edit in Notepad, Open in Hex editor, Set as desktop background, Create shortcut on the desktop, Cut, Copy, Rename, Delete, Delete for good, Properties. |
| Terminal | The output of every program (the last 4000 lines). It opens by itself for console programs and `.bat` files. It has no command line. |
| Task Manager | **Processes**: each program's CPU and memory, which run outside the PS4's seven, and End task. **Performance**: CPU and memory over 60 seconds, and how many of the seven processes are in use. |
| Notepad, hex editor | Text files open in Notepad (Find, Undo, Windows or Unix line ends), others in the hex editor, which overwrites bytes but never inserts them. |

A program's window gets a Windows 11 title bar with minimize, maximize and close. Close asks the program to close;
**End task** ends it at once. Pictures can be set as the desktop's background from Files; there's no picture viewer
or media player.

## Settings

| Page | What's in it |
|---|---|
| System | The console, the memory for Windows programs, the storage left on `/data`, the **screen area** (the PS4's own Display Area setting at first, or 100% to 85%, for TVs that cut the picture's edges), the **Start screen** (Library or Desktop), **Remove WinePS4's files**, the **Quick menu**'s buttons, **Updates** (below), and the credits |
| Bluetooth & devices | **Mouse speed** and **Left stick and touch pad speed** (1 to 20, 10 at first), **Pointer size**, **Open the PS4's keyboard for a text field clicked** (on), and **Controller**: Automatic, Pointer or Programs, with the programs you gave the controller or the pointer |
| Personalization | **Theme** (Dark or Light) and **Background**: a picture (WinePS4's own, or your photo) or a solid colour |
| Apps | Switches for programs and the frame counter, then **Installed apps**, each with its Uninstall button |
| Diagnostics | Logs and reports, each with its own switch |

<a id="updates"></a>
**Updates** (System, both on at first; from v01.58 on):

- **Check for updates**: once WinePS4 is up, and then at most every 6 hours, it asks GitHub for the list of WinePS4's releases
  (`api.github.com`, without an account; nothing about you or your PS4 is sent but the name "WinePS4"). **Check now** asks at once.
- **Download them by itself**: a newer version's package (about 2 GB) goes to `/data/pkg` as `WinePS4-vXX.YY.pkg.part`, and gets
  its real name once its size and SHA-256 checksum are the ones GitHub gives. It needs the package's size and 1 GB more free. It waits while a
  program runs (**Download now** doesn't), and goes on where it was after a lost connection, rest mode or a restart. **Stop** ends it for that version.
- Nothing is installed by itself, and no other file in `/data/pkg` is changed or deleted. Once it is installed, a package can be deleted there.
- Both off, WinePS4 asks GitHub nothing about updates. The same in `env.txt`: `WINEPS4_UPDATE_CHECK=0`, `WINEPS4_UPDATE_DOWNLOAD=0`.

**Apps** (all on at first):

- **Chromium programs in one process**: Steam's, Chrome's, Edge's and Discord's windows each in one process, as the
  PS4 runs seven for the app.
- **Leave out helpers that only take processes**: Steam's start-up probes, overlay window, error reporter and
  hardware updater. (A game's install script, its DirectX and other redistributables, runs.)
- **More than 7 processes (test)**: Windows' services and helpers run outside the PS4's seven, which stay for
  programs and games.
- **3D games on the PS4's GPU (DXVK)**: Direct3D 8 to 11 through DXVK and Vulkan. Off, Wine's own Direct3D draws
  without the GPU.
- **Frame counter** (off at first): the frames a second of the program in front and the time of each, in a corner of the
  screen, at once. The quick menu turns it on and off too. DXVK's own counter, with more figures, is in a game's
  settings.
- **Steam games without Steam**: the Library's **Start without Steam** for Steam games (gbe_fork).
- **Per-game settings**: each game's own settings from the Library; off, all of them are left unread.

**Diagnostics:**

| Switch | At first | What it does |
|---|---|---|
| Freeze report | On | When the desktop stands still for 6 s: where each thread of the app is, the kernel's view too, in `hang.log` |
| Crash trace | On | A program that crashes ends at once, with where it crashed in `wine.log`. Off: Wine's debugger comes up, which takes two more of the seven processes |
| Memory guard | On | When the memory programs share is nearly gone, ends a launcher's web window (Steam's) before the app stands still |
| Budget log | On | The PS4's budget for the app (open files, threads, memory) in `wine.log` |
| Performance log | On | Every 10 s: each process's share of the CPU, the desktop's drawing time, free memory |
| Audio log, Vulkan log, Socket option log, Keyboard log | On | Programs' sound streams, swapchains and frames, refused socket options, and how keyboard presses arrive (never which keys) |
| Hang report | Off | Where Wine is stuck, in `hang.log`, once a program has run for 20 s |
| Wine debug messages | Off | Exceptions and DLL loading in `wine.log` |
| Memory log | Off | Every mapping of WinePS4's memory layer (slow) |
| Direct shared memory | Off | A test: programs' shared memory in the PS4's direct memory |
| End a program that hangs the GPU | On | When the GPU stops at a program's work for 2 s, that program is closed so the PS4 can get its GPU back |
| All of the GPU's pixel units | On | Games draw with all 8 of the PS4's render backends (half of them before v01.52) |
| Draws counted by the GPU | On | Direct3D 12 and OpenGL games may let the GPU say how many draws to make |
| Freed memory goes back | On | Memory a program has freed goes back to the app while it runs, where its graphics can use it |
| Threads take turns | On | Programs' threads get Windows-like time slices (round robin), so a game's busy threads don't keep a core from the others |
| Starvation guard | On | A program's thread left without a core for a quarter second gets a share of one until its work is done |
| Read big files ahead | Off | A game's reads of its big files are remembered and read into memory before it asks, the next time it runs |
| Public DNS for WinePS4's downloads | On | When the PS4's own DNS doesn't find a server WinePS4 itself downloads from (Windows components, Direct3D versions, updates), it is asked for at 1.1.1.1 and 8.8.8.8 (v01.59). Programs' names are never asked for there |
| Vulkan command thread | On | Direct3D 8 to 11 games: a second thread hands DXVK's drawing calls to the GPU's driver (v01.58). Try it off if a game crashes, or is slower than before |
| Main thread first | 64-bit games | A game's first thread gets a core before its other threads. On by itself for 64-bit games in light mode (v01.62) |
| Light mode while games run | On | Steam's or Epic's web window, about 1 GB of memory and one of the seven processes, is closed once a game shows its first picture, or when an installer needs the room. It comes back by itself after (v01.62) |
| Windows in Windows' own order | On | A click goes to the window you see on top, and one sent to the back stays there (v01.62) |
| Frame rate report | Off | Every 10 s in `wine.log`: what a game's frame costs on its busiest threads, and where. For finding out why a game is slow |
| Graphics memory from many pieces | On | A game's graphics memory may be put together from several free pieces (v01.58). Try it off first if a picture is wrong or a game hangs the GPU |
| Memory from many pieces | Off | The same for a program's own memory (on in v01.58 and v01.59, where Windows' own programs were refused memory on a PS4) |
| Shaders in one file | On | A game's compiled shaders are read in one go when it starts, from its second start on, so levels load faster |
| GPU hang trace | Off | Only for a game that hangs the GPU: `gpu-hang.txt` then shows the draw it stopped on. Every game is slower while it is on |
| GPU flight recorder | Off | Only for a game the PS4 closes with a GPU fault. Games run many times slower while it is on |
| Frames overlap | On | A game works on its next frame while the GPU finishes the last one, and one with VSync gives a frame for each refresh of the screen |
| Low resolutions fill the screen | On | A game in a lower display mode (800x600, 1280x720) is made larger to fill the screen, its shape kept |
| Settings for known game engines | On | Unreal Engine 4 and 5 and Unity games start with what those engines need here; a game's settings page has the same switch for that game |
| Graphics settings for Unreal Engine games | On | Unreal Engine 4 and 5 games start with graphics settings the PS4 can keep up with (v01.61): no bloom and smaller shadow maps; Unreal Engine 5's also draw at two thirds of the resolution and without Lumen's light. They go over the game's own graphics menu. A game's settings page has the same switch for that game; a UserEngine.ini you wrote or changed yourself is never touched |
| GDI pictures in shared memory | On | Programs that draw without Direct3D, Vulkan or OpenGL (many older 2D games) hand their picture to the desktop in one copy instead of a row at a time |
| Frame limit sleeps | On | With a frame rate cap, DXVK sleeps until a frame is due instead of keeping a core busy. Try it off if capped frames come unevenly |
| Videos' pictures copied less | On | A game's video pictures go straight into its memory. Try it off if a video shows a broken picture or a game stops in one |
| Touch pad moves a game's pointer | On | A finger drawn across the touch pad moves the pointer of a game that has the controller, and Cross clicks |
| Controller log | On | A line in `wine.log` each time the controller goes to the pointer, a program or the quick menu, and why |

Below them, each of WinePS4's speed-ups and fixes has its own off switch, in case a program misbehaves with it: fast
waits, frames in shared memory, full-screen games shown directly, DXVK's call batching, the sound buffer and XACT's
streaming, launchers' windows waiting during games, and more. Each row says what it does and since which version.

The switches are saved in `/data/WinePS4/env.txt` and apply to programs started afterwards; Direct shared memory
after **Start > Power > Restart WinePS4**.

## Your files

Everything lives in **`/data/WinePS4/`**:

- `prefix/`: Wine's prefix. `prefix/drive_c` is the C: drive, and `C:\users\ps4` is your Windows user folder
  (Desktop, Documents, Downloads, ...). Z: is the whole console.
- `SteamSetup.exe`: Steam's installer, when you put it there.
- `run.txt`: a program to start every time WinePS4 starts, one argument per line (lines starting with `#` are
  skipped).
- `env.txt`: the Settings switches, and any environment variable as `NAME=value`.
- `desktop.ini`, `recent.txt`: the theme, background, pointer speed, start screen, quick menu buttons and frame counter, and your
  recent programs.
- `updates.txt`: what WinePS4 knows of its newest release, and when it last asked.
- `library.txt`, `covers/`, `profiles/`: the Library's list (programs added, removed, renamed), your cover pictures
  (`covers/auto/`: those found on the internet), and each game's own settings.
- `Recycle Bin/`: what you deleted from `/data`.
- `shadercache/`: Vulkan's shaders, made again when missing.
- `ca-certificates.crt` (optional): your own list of root certificates, used instead of the package's.
- `wine.log` (written again at every start), `hang.log`, `crash.log`, `boot-trace.log`: logs for bug reports. The last
  start's are `wine-prev.log`, `hang-prev.log` and `crash-prev.log`.
- `launcher.log`, `start.log` (v01.65 on): how far WinePS4's start came; a start that never showed a picture is kept as
  `start-failed.log`.

**Removing it:** use **Settings > System > Remove WinePS4's files**, then delete the app. Don't delete
`/data/WinePS4` over FTP: `prefix/dosdevices/z:` is a link to the whole console, and an FTP client that follows it
deletes elsewhere or never finishes.

## FAQ

**Which programs work?**
Steam (signing in, its store and library, downloading games), GTA IV (Direct3D 9, 37-60 fps), Bully: Scholarship
Edition (30 fps) and Iron Snout (Direct3D 11, 60 fps) have run on the console; GTA San Andreas starts. Many programs
don't run yet: see [Good to know](#good-to-know) for what's missing. Reports of what runs and what doesn't are
welcome.

**How do I quit a game with the controller?**
Press **touch pad + L1 + R1** for the quick menu, then **Quit game**, Cross twice (see [The quick menu](#the-quick-menu)).

**Can I play games with the controller?**
Yes, since v00.72: games that read controllers get the DualShock 4 as an Xbox controller, and others get it as keys
and the mouse when you hold L1+L2+R1+R2 (see [The controller in games](#the-controller-in-games)).

**The mouse leaves the game and the camera stops turning.**
Since v00.72 a game that hides or locks the cursor gets the mouse as on a PC. If a game still loses it, say which
game in an issue.

**Is this Windows?**
No. Wine runs Windows programs with its own versions of Windows' DLLs, so no Windows licence or Windows files are
needed, and some programs that need Windows itself won't run.

**Why does it say "The PS4 runs 7 Windows processes at once at most"?**
The PS4 gives an app seven processes. WinePS4 starts Windows' background programs outside them and runs each
Chromium program in one process, but when seven programs run, close one before starting another.

**WinePS4 doesn't start, or closes before it shows anything.**
[Open an issue](https://github.com/iHaiDeeZ/WinePS4/issues) with `launcher.log`, `start.log` and `start-failed.log`
from `/data/WinePS4/` (those that are there), and `/data/ps4-kit/boot-trace.log`. The first start needs 1.5 GB of free
space; from v01.65 on, WinePS4 says so when there is less.

**WinePS4 froze.**
Close it from the PS4's home screen, then [open an issue](https://github.com/iHaiDeeZ/WinePS4/issues) with
`wine.log` and `hang.log` from `/data/WinePS4/`, the WinePS4 version, what you were running, and your PS4 model and
firmware. Never attach game files.

**Does it run on a PS4 Pro?**
Yes, as a base PS4 since v01.52. Up to v01.51 the package asked a Pro for its own GPU mode, which WinePS4's GPU driver
isn't set up for, and games could freeze the graphics. For the Pro's faster CPU, turn on Boost Mode in the PS4's own
Settings > System. WinePS4's Settings > System shows the CPU's speed.

## Good to know

- **Processes:** the PS4 runs seven processes for an app. Windows' services and helpers start outside them, and so
  does a program started while seven run, when there's room for it.
- **Memory:** the programs' processes share about 1 GiB of the PS4's memory. Steam's web views take much of it.
  When it's nearly gone, the Memory guard ends Steam's web window instead of letting the app stand still; Steam may
  then need starting again.
- **CPU:** seven 1.6 GHz Jaguar cores, without AVX2. Launchers' web pages are drawn on the CPU, so they're slow.
  WinePS4 runs wineserver and the desktop ahead of programs, and launchers' web helpers behind games.
- **Graphics:** one display mode, 1920 x 1080 at 60 Hz, and one program at a time on the GPU.
- **Memory:** Windows' background programs, explorer and launchers (Steam and its web helper) run a smaller copy
  of the app without the GPU's driver, so they take about half as much of that memory.
- **New and untested on the console yet:** videos and cutscenes (Media Foundation, DirectShow), .NET programs and XNA
  games (Wine Mono), web pages inside programs (wine-gecko), HTTPS for programs, starting Steam games without Steam,
  per-game settings, and v01.29's fix for XACT games' music and speech (Bully). Reports are welcome.
- **Not there yet:** Direct3D 12, the Steam overlay, a clipboard shared with programs (**Paste text** types the
  desktop's text instead), the touch pad and motion sensors in games, and microphones. OpenGL goes through Mesa's
  Zink on Vulkan, and has had little testing.
- How the port works, and what changed in each version: **[NOTES.md](NOTES.md)**. Building it:
  **[docs/BUILDING.md](docs/BUILDING.md)** (it needs [ps4-kit](https://github.com/iHaiDeeZ/ps4-kit), the PS4 base of these ports).

## Thanks

- **[Wine](https://www.winehq.org)** and its developers: everything that runs the programs
- **[DXVK](https://github.com/doitsujin/dxvk)**: Direct3D on Vulkan
- **[Mesa](https://mesa3d.org)**: the RADV Vulkan driver that draws the games
- **[Proton](https://github.com/ValveSoftware/Proton)**: the defaults WinePS4 follows in places, and stability fixes
  from its Wine
- **[prospero-win](https://github.com/leolobato/playden-ps5)** and **[OrbisDesk](https://github.com/jl-casella/OrbisDesk)**:
  the other Wine ports for PlayStation, whose fixes and ideas WinePS4 took up
- **[Wine Mono](https://gitlab.winehq.org/mono/wine-mono)**, **wine-gecko** and
  **[gbe_fork](https://github.com/Detanup01/gbe_fork)**: .NET, web pages, and Steam games without Steam
- **[FreeType](https://freetype.org)**, **[FFmpeg](https://ffmpeg.org)** and **[stb](https://github.com/nothings/stb)**:
  fonts and pictures
- **[OpenOrbis](https://github.com/OpenOrbis)** and **[PacBrew](https://github.com/PacBrew)**: the PS4 toolchains
- **[GoldHEN](https://github.com/GoldHEN/GoldHEN)**: the homebrew enabler WinePS4 runs under

Everyone involved, with licences, is listed in **[CREDITS.md](CREDITS.md)**.

## License and disclaimer

Released under the **GNU Lesser General Public License v2.1 or later**, as Wine. See [LICENSE](LICENSE). The
pieces it carries keep their own licences, listed in [CREDITS.md](CREDITS.md). WinePS4 is made by
**iHaiDeeZ / ShiroKlein**.

This is a fan-made project with no ties to Sony Interactive Entertainment, Microsoft, Valve or the Wine project.
PlayStation and PS4 are trademarks of Sony Interactive Entertainment, Windows is a trademark of Microsoft, and
Steam is a trademark of Valve. Please only run programs and games you own. This project won't help you find or
share them.
