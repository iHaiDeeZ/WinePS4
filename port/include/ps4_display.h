/* WinePS4: how Windows programs' windows reach the desktop, and its input reaches them.
 *
 * Windows: every program process's display driver (wineps4.drv, dlls/wineps4.drv in the Wine tree)
 * connects to the desktop's socket and sends its top-level windows: where they are, whether they
 * show, their title, and the pixels that changed. The desktop keeps a copy of each window and draws
 * them over its own (shell/winwindows.cpp).
 *
 * Input: the desktop writes the PS4's mouse, pad and keyboard as records into a pipe the wineserver
 * reads in its own loop (server/queue.c), which queues them like a PC's hardware input: the server
 * knows the windows, so it picks the one under the cursor or with the focus.
 */
#ifndef WINEPS4_DISPLAY_H
#define WINEPS4_DISPLAY_H

#include <stdint.h>

#define PS4_DISPLAY_SOCKET "/data/WinePS4/.display"
#define PS4_DISPLAY_WIDTH  1920
#define PS4_DISPLAY_HEIGHT 1080

/* --- program -> desktop (the socket) ------------------------------------------------------------- */

enum ps4_display_msg
{
    PS4_DISPLAY_HELLO = 1,  /* pid: a program connected */
    PS4_DISPLAY_WINDOW,     /* where a window is, if it shows */
    PS4_DISPLAY_PIXELS,     /* changed pixels: rows of (right - left) * 4 bytes follow */
    PS4_DISPLAY_TITLE,      /* UTF-8 title follows (size - header) */
    PS4_DISPLAY_DESTROY,    /* the window is gone */
    PS4_DISPLAY_RAISE,      /* the window was activated: on top */
    PS4_DISPLAY_TEXT,       /* what takes text in the window now (flags = PS4_TEXT_*): the desktop opens
                               the PS4's keyboard for a text field clicked */
    PS4_DISPLAY_CURSOR,     /* the program's mouse cursor (flags = PS4_CURSOR_*), drawn by the desktop over
                               its windows: hwnd = the cursor's handle; left, top = its hot spot; width,
                               height = its size; IMAGE: width * height Windows ARGB pixels follow */
    PS4_DISPLAY_FRAME_SHM,  /* (v01.10) a frame in the program's shared memory (struct ps4_frame_shm), as PIXELS
                               but nothing follows: client_left = its slot, client_top = the memory's number
                               (named PS4_FRAME_SHM_NAME), client_right = the frame's count; its pixels are the
                               desktop's canvas order already (R8G8B8A8, alpha 255), rows packed */
};

/* FRAME_SHM: a program's frames for the desktop, two slots; the desktop copies a slot into its window and
 * sets done[slot] = sent[slot]; the program writes only a slot whose done equals its sent */
#define PS4_FRAME_SHM_NAME  "/wineps4-frames-%d-%u"   /* pid, number */
#define PS4_FRAME_SHM_MAGIC 0x46534d31
#define PS4_FRAME_SHM_HEAD  4096
struct ps4_frame_shm
{
    uint32_t magic;
    uint32_t slot_size;              /* bytes; slot i at PS4_FRAME_SHM_HEAD + i * slot_size */
    volatile uint32_t sent[2];       /* the program: the count of the frame in it */
    volatile uint32_t done[2];       /* the desktop: the count of the frame it took from it */
    volatile uint32_t shown;         /* (v01.56) the desktop: the count of the newest frame it put on the screen, or
                                      * into its own picture; a program that draws with VSync sends the next one then */
    volatile uint32_t gpu_frame_us;  /* (v01.56) the program: the GPU's busy time for a frame, in us, and its share of */
    volatile uint32_t gpu_permille;  /* the time, in thousandths, over the last half second (0: not known) */
};

/* CURSOR: none (SetCursor(NULL), ShowCursor(FALSE): games hide it), one of Windows' own (right = its
 * OCR_* number: the desktop draws its own of that shape), or a picture of the program's */
#define PS4_CURSOR_HIDDEN 0x001
#define PS4_CURSOR_SYSTEM 0x002
#define PS4_CURSOR_IMAGE  0x004

#define PS4_WINDOW_VISIBLE      0x001
#define PS4_WINDOW_TOPMOST      0x002
#define PS4_WINDOW_LAYERED      0x004  /* pixels carry alpha */
#define PS4_WINDOW_POPUP        0x008  /* menus, tooltips, ...: no taskbar button */
#define PS4_WINDOW_CAPTION      0x010  /* Windows draws a title bar (caption_*): the desktop draws its own over it */
#define PS4_WINDOW_MAXIMIZED    0x020
#define PS4_WINDOW_MINIMIZED    0x040
#define PS4_WINDOW_CAN_MINIMIZE 0x080
#define PS4_WINDOW_CAN_MAXIMIZE 0x100

/* PIXELS: the pixels are R8G8B8A8 (a Vulkan frame), not Windows' B8G8R8X8 */
#define PS4_PIXELS_RGBA         0x001
#define PS4_PIXELS_FIT          0x002  /* complete smaller frame for a full-screen client */
#define PS4_PIXELS_FRAME        0x004  /* (v01.56) a frame the program presented (Vulkan, OpenGL), not GDI's changed
                                          pixels: caption_left = the frames it stands for, itself and those before it
                                          that the desktop had no time for (its frame counter) */

/* TEXT: a caret shown or moved in the window (Windows' edit boxes: left..bottom is it on the screen), or
 * the field Chromium's text services focus (msctf: none, a text field or a password field) */
#define PS4_TEXT_NONE     0x0
#define PS4_TEXT_FIELD    0x1
#define PS4_TEXT_PASSWORD 0x2
#define PS4_TEXT_CARET    0x4
/* msctf tells the display driver through NotifyIMEStatus: this or'ed with NONE, FIELD or PASSWORD
 * (imm32's own statuses are the IME's open state, 0 or 1) */
#define PS4_TEXT_STATUS   0x57505300

struct ps4_display_header
{
    uint32_t type;
    uint32_t size;      /* of the whole message, header included */
    uint64_t hwnd;
    int32_t  pid;
    uint32_t flags;     /* PS4_WINDOW_* (WINDOW) */
    int32_t  left, top, right, bottom;  /* WINDOW: the surface on the screen; PIXELS: the rect in it */
    int32_t  width, height;             /* WINDOW: the surface size */
    /* WINDOW: the client area and the title bar (the window's, with its buttons) on the screen */
    int32_t  client_left, client_top, client_right, client_bottom;
    int32_t  caption_left, caption_top, caption_right, caption_bottom;
};

/* --- desktop -> wineserver (the pipe) ------------------------------------------------------------ */

enum ps4_input_type
{
    PS4_INPUT_MOUSE = 1,  /* x, y in screen pixels (always absolute), flags = MOUSEEVENTF_*, data = wheel */
    PS4_INPUT_KEY,        /* vkey + scan, flags = KEYEVENTF_* (KEYEVENTF_UNICODE: scan is the character) */
    PS4_INPUT_END_PROGRAMS, /* the desktop is ending: every program process is killed (ps4_end_programs) */
    PS4_INPUT_SYSCOMMAND, /* x = the window, data = SC_* (WM_SYSCOMMAND): its title bar's buttons, the taskbar */
    PS4_INPUT_MOUSE_BY,   /* x, y = how far the mouse moved (a PC mouse's counts), flags = MOUSEEVENTF_* without
                             ABSOLUTE, data = wheel: Windows moves the cursor (within ClipCursor's rect) and
                             games reading raw input get the movement even at the screen's edge */
};

/* --- wineserver -> desktop -----------------------------------------------------------------------
 * The cursor as Windows has it, written by the wineserver (server/queue.c) and read by the desktop:
 * the same process (the server is a thread of the desktop's), so no messages. A game that clips the
 * cursor to its window (ClipCursor) or puts it back in the middle each frame (SetCursorPos) moves it
 * itself: the desktop's pointer follows. */
struct ps4_server_cursor_state
{
    volatile int x, y;                   /* where the cursor is */
    volatile int clip_left, clip_top, clip_right, clip_bottom;  /* where it may go (the screen when not clipped) */
    volatile int clipped;                /* a program clipped it to less than the screen */
    volatile unsigned int warps;         /* how many times a program put it somewhere (SetCursorPos) */
    volatile unsigned int clips;         /* how many times the clipping changed */
};
#ifdef __cplusplus
extern "C" struct ps4_server_cursor_state ps4_server_cursor;
#else
extern struct ps4_server_cursor_state ps4_server_cursor;
#endif

/* (v01.62) the top-level windows from the top down (server/window.c), read by the desktop while the server may be
 * writing it: seq is odd meanwhile, and another one after (ps4_zorder_read) */
#define PS4_ZORDER_MAX 1024
struct ps4_server_zorder
{
    volatile unsigned int seq;
    volatile unsigned int count;
    volatile unsigned int windows[PS4_ZORDER_MAX];  /* handles */
};
#ifdef __cplusplus
extern "C" struct ps4_server_zorder ps4_server_zorder;
#else
extern struct ps4_server_zorder ps4_server_zorder;
#endif

/* the list into out (PS4_ZORDER_MAX of them): how many, or -1: it is being written, the next look has it */
static inline int ps4_zorder_read( const struct ps4_server_zorder *z, unsigned int *out, unsigned int *seq )
{
    const unsigned int before = __atomic_load_n( &z->seq, __ATOMIC_SEQ_CST );
    unsigned int i, count = z->count;

    if ((before & 1) || count > PS4_ZORDER_MAX) return -1;
    for (i = 0; i < count; i++) out[i] = z->windows[i];
    __atomic_thread_fence( __ATOMIC_SEQ_CST );
    if (__atomic_load_n( &z->seq, __ATOMIC_SEQ_CST ) != before) return -1;
    *seq = before;
    return (int)count;
}

/* a WM_SYSCOMMAND of WinePS4's own: the window comes to the front (restored if minimized), as Windows'
 * taskbar does it (wineps4.drv's SysCommand) */
#define PS4_SC_ACTIVATE 0xf1f0

struct ps4_input_record
{
    uint32_t type;
    int32_t  x, y;
    uint32_t flags;
    int32_t  data;
    uint16_t vkey, scan;
};

#ifdef __cplusplus
extern "C" {
#endif
/* the desktop's side: queues a record for the wineserver (server/queue.c); 0 if it could not */
int ps4_server_input( const struct ps4_input_record *record );
#ifdef __cplusplus
}
#endif

#endif
