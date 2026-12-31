/*
 * wineps4.drv's Vulkan (WinePS4): programs' Vulkan, and Direct3D through DXVK, on the PS4's GPU (RADV, linked into
 * the app), shown in their windows on the desktop
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * A program's process has no screen of its own (the desktop has VideoOut), so a window's surface is a headless one
 * of ps4-kit's window system (gpu/ps4_vk_wsi.cpp), in its window mode: its swapchain images are the window's size,
 * in memory the CPU reads, and each present hands the GPU's finished frame to present_frame below, which sends it to
 * the desktop as the window's pixels, as the window's GDI surface sends its own.
 */

#if 0
#pragma makedep unix
#endif

#include "config.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>
#include <sys/mman.h>
#include <tmmintrin.h>

#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "ps4drv.h"
#include "wine/debug.h"
#include "wine/list.h"
#include "wine/vulkan.h"
#include "wine/vulkan_driver.h"

WINE_DEFAULT_DEBUG_CHANNEL(vulkan);

/* ps4-kit's window system: frames to this instead of VideoOut; its log lines (swapchains made, frames a second) */
extern void ps4kit_set_window_present( void (*hook)( unsigned long long surface, const void *pixels, unsigned width,
                                                     unsigned height, unsigned row_bytes, int bgra ) );
extern void ps4kit_set_log( void (*log)( const char *line ) );

/* (v01.56) The same without the wait for the GPU in the present: begin in the present, on the program's thread; show on
 * a thread of the window system's once the GPU has drawn the frame (which is no Wine thread) */
struct ps4kit_window_frame
{
    unsigned long long surface;
    const void *pixels;
    unsigned width, height, row_bytes;
    int bgra;
    int vsync;
    unsigned char app[192] __attribute__((aligned(8)));
};
C_ASSERT( sizeof(struct ps4_display_header) <= sizeof(((struct ps4kit_window_frame *)0)->app) );
extern void ps4_frame_presented( void );  /* (port/ps4_framereport.c: the frame rate report counts them) */
extern void ps4kit_set_window_frames( int (*begin)( struct ps4kit_window_frame *frame ),
                                      void (*show)( struct ps4kit_window_frame *frame ) );
extern int ps4kit_gpu_load( unsigned *frame_us, unsigned *busy_permille );

/* Settings > Diagnostics > Vulkan log (WINEPS4_VULKAN_LOG=0: none) */
static void vulkan_log( const char *line )
{
    size_t len = strlen( line );

    while (len && line[len - 1] == '\n') len--;
    fprintf( stderr, "wineps4 vulkan: %.*s\n", (int)len, line );
}

struct ps4_client_surface
{
    struct client_surface client;
    unsigned long long    host;   /* its headless surface (the swapchain's, in present_frame) */
    struct list           entry;  /* in surfaces */
};

static pthread_mutex_t surfaces_lock = PTHREAD_MUTEX_INITIALIZER;
static struct list surfaces = LIST_INIT( surfaces );

static void ps4drv_client_surface_destroy( struct client_surface *client )
{
    struct ps4_client_surface *surface = CONTAINING_RECORD( client, struct ps4_client_surface, client );

    pthread_mutex_lock( &surfaces_lock );
    list_remove( &surface->entry );
    pthread_mutex_unlock( &surfaces_lock );
}

static void ps4drv_client_surface_detach( struct client_surface *client )
{
}

static void ps4drv_client_surface_update( struct client_surface *client )
{
}

/* (the frame went to the desktop in present_frame, as the swapchain presented it) */
static void ps4drv_client_surface_present( struct client_surface *client, HDC hdc )
{
}

static const struct client_surface_funcs ps4drv_client_surface_funcs =
{
    .destroy = ps4drv_client_surface_destroy,
    .detach = ps4drv_client_surface_detach,
    .update = ps4drv_client_surface_update,
    .present = ps4drv_client_surface_present,
};

/* The window of a headless surface, 0 if it has none (any more) */
static HWND surface_window( unsigned long long host )
{
    struct ps4_client_surface *surface;
    HWND hwnd = 0;

    pthread_mutex_lock( &surfaces_lock );
    LIST_FOR_EACH_ENTRY( surface, &surfaces, struct ps4_client_surface, entry )
        if (surface->host == host)
        {
            hwnd = surface->client.hwnd;
            break;
        }
    pthread_mutex_unlock( &surfaces_lock );
    return hwnd;
}

/* A frame the GPU has drawn for a surface (ps4-kit's window system, in vkQueuePresentKHR): into its window's
 * client area, on the desktop's copy of the top-level window it is in */
static void present_frame( unsigned long long host, const void *pixels, unsigned width, unsigned height,
                           unsigned row_bytes, int bgra )
{
    HWND hwnd = surface_window( host );

    if (hwnd) ps4drv_present_pixels( hwnd, pixels, width, height, row_bytes, bgra );
}

/* (v01.57) Frames made larger here: a game in a lower display mode (window.c), and one whose frame is smaller than its
 * full-screen window, which the desktop did before (PS4_PIXELS_FIT, every point to its nearest). In the program's
 * present or its frame thread, not in the desktop: the desktop gets a whole-screen frame and shows it straight from the
 * shared memory, as any other full-screen game's. The message of such a frame has this flag (it stays in here) and the
 * picture's place in client_*, within the message's rect; what is around it is black. */
#define FRAME_SCALED 0x10000000

/* where a point is taken from, and how much of the one after that (of 64) */
struct scale_step { int at; unsigned char weight; };

static struct
{
    int src, dst;
    int *at;                     /* for each of a row's dst points, and room for four more */
    __m128i *weights;            /* for two of them each */
    __m128i *rows[2];            /* the two source rows used last, already dst wide */
    int row[2];
} scaler;  /* (with present_lock held) */

static struct scale_step scale_step( int i, int dst, int src )
{
    /* the middle of the point, in 1/64 of a source point */
    const long long at = ((2ll * i + 1) * src * 64 / dst - 64) / 2;
    struct scale_step step;

    if (at <= 0 || src < 2) step.at = 0, step.weight = 0;
    else if (at >= (src - 1) * 64ll) step.at = src - 2, step.weight = 64;
    else step.at = (int)(at >> 6), step.weight = (unsigned char)(at & 63);
    return step;
}

/* two points of a row from the four they are between, 16 bits a colour */
static inline __m128i scale_two( const uint32_t *src, const int *at, __m128i weights )
{
    const __m128i pairs = _mm_setr_epi8( 0, 4, 1, 5, 2, 6, 3, 7, 8, 12, 9, 13, 10, 14, 11, 15 );
    const __m128i v = _mm_unpacklo_epi64( _mm_loadl_epi64( (const __m128i *)(src + at[0]) ),
                                          _mm_loadl_epi64( (const __m128i *)(src + at[1]) ));
    return _mm_srli_epi16( _mm_add_epi16( _mm_maddubs_epi16( _mm_shuffle_epi8( v, pairs ), weights ), _mm_set1_epi16( 32 ) ), 6 );
}

static void scale_row( __m128i *dst, const uint32_t *src )
{
    const int *at = scaler.at, *end = scaler.at + scaler.dst;
    const __m128i *weights = scaler.weights;

    if (scaler.src < 2)
    {
        int x;
        for (x = 0; x < scaler.dst; x++) ((uint32_t *)dst)[x] = src[0];
        return;
    }
    for (; at < end; at += 4, weights += 2)  /* (the row has room for three more) */
        _mm_storeu_si128( dst++, _mm_packus_epi16( scale_two( src, at, _mm_loadu_si128( weights ) ),
                                                   scale_two( src, at + 2, _mm_loadu_si128( weights + 1 ) )));
}

/* a frame of width x height into the points place of a picture of cols x rows, each a mix of the four around it;
 * swap: B8G8R8X8 into R8G8B8A8 */
static BOOL scale_frame( uint32_t *dst, int cols, int rows, const RECT *place, const char *pixels, unsigned row_bytes,
                         int width, int height, BOOL swap )
{
    const __m128i alpha = _mm_set1_epi32( (int)0xff000000u );
    const __m128i order = swap ? _mm_setr_epi8( 2, 1, 0, 3, 6, 5, 4, 7, 10, 9, 8, 11, 14, 13, 12, 15 )
                               : _mm_setr_epi8( 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 );
    const __m128i half = _mm_set1_epi16( 32 );
    const int w = place->right - place->left, h = place->bottom - place->top;
    int x, y;

    if (w <= 0 || h <= 0 || width <= 0 || height <= 0) return FALSE;
    if (scaler.dst != w || scaler.src != width)
    {
        free( scaler.at );
        free( scaler.weights );
        free( scaler.rows[0] );
        free( scaler.rows[1] );
        scaler.dst = 0;
        scaler.at = malloc( (size_t)(w + 4) * sizeof(*scaler.at) );
        scaler.weights = malloc( (size_t)(w + 4) / 2 * sizeof(*scaler.weights) );
        scaler.rows[0] = malloc( (size_t)(w + 8) * 4 );
        scaler.rows[1] = malloc( (size_t)(w + 8) * 4 );
        if (!scaler.at || !scaler.weights || !scaler.rows[0] || !scaler.rows[1]) return FALSE;
        for (x = 0; x < ((w + 3) & ~3); x += 2)
        {
            const struct scale_step a = scale_step( min( x, w - 1 ), w, width ), b = scale_step( min( x + 1, w - 1 ), w, width );
            scaler.at[x] = a.at;
            scaler.at[x + 1] = b.at;
            _mm_storeu_si128( scaler.weights + x / 2, _mm_unpacklo_epi64( _mm_set1_epi16( (short)((64 - a.weight) | a.weight << 8) ),
                                                                          _mm_set1_epi16( (short)((64 - b.weight) | b.weight << 8) )));
        }
        scaler.src = width;
        scaler.dst = w;
    }
    scaler.row[0] = scaler.row[1] = -1;  /* (another frame's) */

    for (y = 0; y < rows; y++, dst += cols)
    {
        struct scale_step step;
        __m128i weights, *above, *below;
        int k, i;

        if (y < place->top || y >= place->bottom)
        {
            for (x = 0; x < cols; x++) dst[x] = 0xff000000u;
            continue;
        }
        step = scale_step( y - place->top, h, height );
        for (i = 0; i < 2; i++)  /* its two rows, in the place their number says */
        {
            const int row = min( step.at + i, height - 1 );
            if (scaler.row[row & 1] == row) continue;
            scale_row( scaler.rows[row & 1], (const uint32_t *)(pixels + (size_t)row * row_bytes) );
            scaler.row[row & 1] = row;
        }
        k = step.at & 1;
        above = scaler.rows[k];
        below = scaler.rows[height > 1 ? k ^ 1 : k];
        weights = _mm_set1_epi16( (short)((64 - step.weight) | step.weight << 8) );
        for (x = 0; x < place->left; x++) dst[x] = 0xff000000u;
        for (i = 0; i < w; i += 4)
        {
            const __m128i a = _mm_loadu_si128( above++ ), b = _mm_loadu_si128( below++ );
            const __m128i lo = _mm_srli_epi16( _mm_add_epi16( _mm_maddubs_epi16( _mm_unpacklo_epi8( a, b ), weights ), half ), 6 );
            const __m128i hi = _mm_srli_epi16( _mm_add_epi16( _mm_maddubs_epi16( _mm_unpackhi_epi8( a, b ), weights ), half ), 6 );
            const __m128i v = _mm_or_si128( _mm_shuffle_epi8( _mm_packus_epi16( lo, hi ), order ), alpha );
            if (i + 4 <= w) _mm_storeu_si128( (__m128i *)(dst + place->left + i), v );
            else
            {
                uint32_t rest[4];
                _mm_storeu_si128( (__m128i *)rest, v );
                memcpy( dst + place->left + i, rest, (w - i) * 4 );
            }
        }
        for (x = place->right; x < cols; x++) dst[x] = 0xff000000u;
    }
    return TRUE;
}

static RECT scaled_place( const struct ps4_display_header *msg )
{
    const RECT place = { msg->client_left, msg->client_top, msg->client_right, msg->client_bottom };
    return place;
}

/* (v00.85) Frames go to the desktop from a thread of their own. A 1920x1080 frame is 8 MiB: written into the
 * desktop's socket inside the program's present, the program waited each frame until the desktop had read it and
 * turned it into its window's pixels (GTA San Andreas drew some 15 frames a second at 20% of the cores, and its
 * sound threads waited with it). Now the present copies the frame once and goes on; the sender writes the newest
 * one, and a frame the desktop had no time for is replaced by the next (as a mailbox swapchain drops one).
 * WINEPS4_FRAMES_ASYNC=0 (Settings > Diagnostics): in the present, as before. */
struct queued_frame
{
    struct ps4_display_header msg;
    char  *bits;
    size_t size, capacity;
};
static pthread_mutex_t frames_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t frames_cond = PTHREAD_COND_INITIALIZER;
static struct queued_frame frames[2];
static int frame_pending = -1, frame_sending = -1, frame_sender = 0;  /* (frame_sender: 1 running, -1 off) */

static void *frame_sender_thread( void *arg )
{
    for (;;)
    {
        int i;

        pthread_mutex_lock( &frames_lock );
        while (frame_pending < 0) pthread_cond_wait( &frames_cond, &frames_lock );
        i = frame_pending;
        frame_pending = -1;
        frame_sending = i;
        pthread_mutex_unlock( &frames_lock );

        ps4drv_send_frame_packed( &frames[i].msg, frames[i].bits );

        pthread_mutex_lock( &frames_lock );
        frame_sending = -1;
        pthread_mutex_unlock( &frames_lock );
    }
    return NULL;
}

/* the frame queued for the sender; FALSE: send it here */
static BOOL queue_frame( const struct ps4_display_header *msg, const void *pixels, unsigned row_bytes, unsigned width,
                         unsigned height )
{
    const size_t row_size = (size_t)(msg->right - msg->left) * 4, rows = msg->bottom - msg->top, size = row_size * rows;
    struct queued_frame *frame;
    const char *src = pixels;
    int lost = 0;  /* (v01.56) the frames the ones replaced stood for: the desktop's frame counter has them too */
    char *dst;
    size_t y;
    int i;

    if (!frame_sender)
    {
        const char *setting = getenv( "WINEPS4_FRAMES_ASYNC" );
        pthread_t thread;

        frame_sender = -1;
        if ((!setting || strcmp( setting, "0" )) && ps4drv_display_ready() &&
            !pthread_create( &thread, NULL, frame_sender_thread, NULL ))
        {
            pthread_detach( thread );
            frame_sender = 1;
        }
    }
    if (frame_sender < 0) return FALSE;

    pthread_mutex_lock( &frames_lock );
    i = frame_sending == 0 ? 1 : 0;
    if (frame_pending == i)  /* (the desktop had no time for it: this one instead) */
    {
        lost = frames[i].msg.caption_left;
        frame_pending = -1;
    }
    pthread_mutex_unlock( &frames_lock );

    frame = &frames[i];
    if (frame->capacity < size)
    {
        char *bits = realloc( frame->bits, size );
        if (!bits) return FALSE;
        frame->bits = bits;
        frame->capacity = size;
    }
    if (msg->flags & FRAME_SCALED)
    {
        const RECT place = scaled_place( msg );
        if (!scale_frame( (uint32_t *)frame->bits, (int)(row_size / 4), (int)rows, &place, pixels, row_bytes, width, height, FALSE ))
            return FALSE;
    }
    else for (y = 0, dst = frame->bits; y < rows; y++, src += row_bytes, dst += row_size) memcpy( dst, src, row_size );
    frame->size = size;

    pthread_mutex_lock( &frames_lock );
    frame->msg = *msg;
    if (msg->flags & FRAME_SCALED)
    {
        frame->msg.flags &= ~FRAME_SCALED;
        frame->msg.client_left = frame->msg.client_top = frame->msg.client_right = frame->msg.client_bottom = 0;
    }
    if (frame_pending >= 0) lost += frames[frame_pending].msg.caption_left;
    frame->msg.caption_left += lost;
    frame_pending = i;
    pthread_cond_signal( &frames_cond );
    pthread_mutex_unlock( &frames_lock );
    return TRUE;
}

/* (v01.10) Frames in shared memory. Through the socket a 1920x1080 frame (8 MiB) was copied five times on the
 * CPU: into the sender's queue, into the socket and out of it (the kernel), into the desktop's canvas order and
 * into its window (GTA IV at 40 frames a second: the desktop's display client 64% of a core, the sender 30%).
 * Now the present copies it once, already in the canvas's order, into one of two slots of memory the desktop maps
 * too, and sends a header saying which; the desktop copies it into its window. A frame that finds both slots
 * still unread is dropped (the desktop had no time for it, as the queue did). WINEPS4_FRAMES_SHM=0: the socket. */
extern int ps4_named_shm( const char *name, unsigned long long size );
extern void ps4_named_shm_unlink( const char *name );

static struct
{
    int state;                   /* 0 not tried, 1 on, -1 off */
    struct ps4_frame_shm *head;
    size_t map_size;
    unsigned int number, count, next;
    BOOL no_gdi;                 /* (v01.57) no memory for a window's whole surface: GDI's pixels by the socket */
    BOOL told;                   /* (v01.57) the desktop was sent this memory's number */
    BOOL read;                   /* (v01.57) it has read one of GDI's pictures from it */
    int dropped;                 /* (v01.56) frames dropped since the last one that went */
    char name[64];
} shm_frames;
static pthread_mutex_t present_lock = PTHREAD_MUTEX_INITIALIZER;

static BOOL shm_frames_make( size_t frame_size )
{
    size_t slot = (frame_size + 0xffff) & ~(size_t)0xffff, size = PS4_FRAME_SHM_HEAD + 2 * slot;
    void *p;
    int fd;

    if (shm_frames.head)
    {
        munmap( shm_frames.head, shm_frames.map_size );
        /* (the desktop's mapping of it stays until it lets go. v01.57: the desktop drops the name itself when it maps
         * the memory, which it may not have done yet: GDI's pixels in it must not get lost) */
        if (!shm_frames.told) ps4_named_shm_unlink( shm_frames.name );
        shm_frames.told = shm_frames.read = FALSE;
        shm_frames.head = NULL;
    }
    snprintf( shm_frames.name, sizeof(shm_frames.name), PS4_FRAME_SHM_NAME, (int)getpid(), ++shm_frames.number );
    if ((fd = ps4_named_shm( shm_frames.name, size )) == -1)
    {
        fprintf( stderr, "wineps4.drv: no shared memory for frames (%s): %s; through the socket\n", shm_frames.name, strerror( errno ));
        return FALSE;
    }
    p = mmap( NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0 );
    close( fd );
    if (p == MAP_FAILED)
    {
        fprintf( stderr, "wineps4.drv: frames' shared memory not mapped: %s; through the socket\n", strerror( errno ));
        ps4_named_shm_unlink( shm_frames.name );
        return FALSE;
    }
    shm_frames.head = p;
    shm_frames.map_size = size;
    shm_frames.head->slot_size = (uint32_t)slot;
    shm_frames.head->shown = shm_frames.count;
    shm_frames.head->magic = PS4_FRAME_SHM_MAGIC;
    return TRUE;
}

/* rows into the canvas's order: R8G8B8A8, alpha 255 (shell/winwindows.cpp's to_canvas did this) */
static void shm_frames_copy( uint32_t *dst, const char *src, unsigned row_bytes, size_t cols, size_t rows, int rgba )
{
    const __m128i alpha = _mm_set1_epi32( (int)0xff000000u );
    const __m128i swap = _mm_setr_epi8( 2, 1, 0, 3, 6, 5, 4, 7, 10, 9, 8, 11, 14, 13, 12, 15 );
    size_t y, x;

    for (y = 0; y < rows; y++, src += row_bytes, dst += cols)
    {
        const uint32_t *s = (const uint32_t *)src;
        for (x = 0; x + 4 <= cols; x += 4)
        {
            __m128i v = _mm_loadu_si128( (const __m128i *)(s + x) );
            if (!rgba) v = _mm_shuffle_epi8( v, swap );
            _mm_storeu_si128( (__m128i *)(dst + x), _mm_or_si128( v, alpha ));
        }
        for (; x < cols; x++)
        {
            const uint32_t v = s[x];
            dst[x] = rgba ? 0xff000000 | v : 0xff000000 | (v & 0x0000ff00) | ((v >> 16) & 0xff) | ((v & 0xff) << 16);
        }
    }
}

/* whether frames go through shared memory (from a Wine thread the first time) */
static BOOL shm_frames_on(void)
{
    if (!shm_frames.state)
    {
        const char *setting = getenv( "WINEPS4_FRAMES_SHM" );
        shm_frames.state = (setting && !strcmp( setting, "0" )) || !ps4drv_display_ready() ? -1 : 1;
    }
    return shm_frames.state > 0;
}

/* (v01.57) a slot the desktop has read (slot; -1: either, the one to write next first), waited for ms at most; -1: none.
 * Its display client is at them whatever the desktop draws meanwhile. */
static int wait_read( const struct ps4_frame_shm *h, int slot, int ms )
{
    struct timespec start = { 0 }, now;
    unsigned int i, k;

    for (;;)
    {
        for (k = 0; k < 2; k++)
        {
            i = (shm_frames.next + k) & 1;
            if ((slot < 0 || i == slot) && h->done[i] == h->sent[i]) return i;
        }
        if (ms <= 0) return -1;
        clock_gettime( CLOCK_MONOTONIC, &now );
        if (!start.tv_sec) start = now;
        if ((now.tv_sec - start.tv_sec) * 1000 + (now.tv_nsec - start.tv_nsec) / 1000000 >= ms) return -1;
        usleep( 200 );
    }
}

/* TRUE: the frame went (or was dropped) through shared memory. keep (GDI's pixels): never dropped; FALSE when the
 * desktop leaves both slots unread */
static BOOL shm_frame( const struct ps4_display_header *msg, const void *pixels, unsigned row_bytes, unsigned width,
                       unsigned height, BOOL keep )
{
    const size_t cols = msg->right - msg->left, rows = msg->bottom - msg->top;
    size_t size = cols * rows * 4;
    struct ps4_display_header note = *msg;
    struct ps4_frame_shm *h;
    int i;

    if (!shm_frames_on() || (keep && shm_frames.no_gdi)) return FALSE;
    /* (a slot for all of the window at once, in whole MiB: its changes come in all sizes, and it may grow) */
    if (keep) size = ((size_t)msg->width * msg->height * 4 + 0xfffff) & ~(size_t)0xfffff;

    if ((!shm_frames.head || shm_frames.head->slot_size < size) && !shm_frames_make( size ))
    {
        if (keep) shm_frames.no_gdi = TRUE;  /* (a window's surface may be much larger than a frame) */
        else shm_frames.state = -1;
        return FALSE;
    }
    h = shm_frames.head;
    i = wait_read( h, -1, keep ? 20 : 0 );
    if (i < 0 && keep) return FALSE;
    if (i < 0)  /* both still unread: the desktop had no time for this one */
    {
        shm_frames.dropped++;
        return TRUE;
    }
    if (msg->flags & FRAME_SCALED)
    {
        const RECT place = scaled_place( msg );
        if (!scale_frame( (uint32_t *)((char *)h + PS4_FRAME_SHM_HEAD + (size_t)i * h->slot_size), (int)cols, (int)rows,
                          &place, pixels, row_bytes, width, height, !(msg->flags & PS4_PIXELS_RGBA) ))
            return TRUE;
        note.flags &= ~FRAME_SCALED;
        note.client_bottom = 0;
    }
    else shm_frames_copy( (uint32_t *)((char *)h + PS4_FRAME_SHM_HEAD + (size_t)i * h->slot_size), pixels, row_bytes,
                          cols, rows, msg->flags & PS4_PIXELS_RGBA );
    __sync_synchronize();
#ifndef WINEPS4_LITE
    if (!keep)
    {
        unsigned int frame_us, permille;
        ps4kit_gpu_load( &frame_us, &permille );
        h->gpu_frame_us = frame_us;
        h->gpu_permille = permille;
    }
#endif
    h->sent[i] = ++shm_frames.count;
    shm_frames.next = i ^ 1;
    note.type = PS4_DISPLAY_FRAME_SHM;
    note.client_left = (int)i;
    note.client_top = (int)shm_frames.number;
    note.client_right = (int)shm_frames.count;
    if (!keep)
    {
        note.caption_left += shm_frames.dropped;  /* (the desktop's frame counter: the program's frames, all of them) */
        shm_frames.dropped = 0;
    }
    if (ps4drv_send( &note, NULL, 0 )) shm_frames.told = TRUE;
    else
    {
        h->done[i] = h->sent[i];  /* (no desktop: nobody will read it) */
    }
    /* (v01.57) GDI's first picture in each memory: a desktop that couldn't open it leaves it unread, and a window's
     * picture isn't sent again as a game's next frame is. It goes by the socket too then, and the later ones do. */
    if (keep && !shm_frames.read && !(shm_frames.read = wait_read( h, i, 500 ) >= 0))
    {
        shm_frames.no_gdi = TRUE;
        fprintf( stderr, "wineps4.drv: the desktop doesn't read GDI's pictures from %s: through the socket\n", shm_frames.name );
        return FALSE;
    }
    return TRUE;
}

/* (v01.57) A frame that isn't drawn point for point: the message's rect and the picture's place in it. In a lower display
 * mode (window.c) the frame has the mode's points and its window the screen's; a frame smaller than the full-screen
 * window it is for keeps its shape. FALSE: as it is. */
static BOOL scaled_message( struct ps4_display_header *msg, HWND hwnd, HWND top, UINT dpi, int width, int height )
{
    RECT visible, screen, window, client, place;
    int w, h;

    if (!ps4drv_scales() || !ps4drv_window_place( top, &visible, &screen )) return FALSE;
    if (NtUserGetWinMonitorDpi( hwnd, MDT_RAW_DPI ) != dpi || !EqualRect( &visible, &screen ))
    {
        /* where the client area is in the window, in the screen's points (rounded: the window's own size when it fills it) */
        if (!NtUserGetWindowRect( top, &window, dpi ) || !NtUserGetClientRect( hwnd, &client, dpi )) return FALSE;
        NtUserMapWindowPoints( hwnd, 0, (POINT *)&client, 2, dpi );
        w = window.right - window.left;
        h = window.bottom - window.top;
        if (w <= 0 || h <= 0 || IsRectEmpty( &client )) return FALSE;
        SetRect( &place,
                 (client.left - window.left) * (screen.right - screen.left) / w,
                 (client.top - window.top) * (screen.bottom - screen.top) / h,
                 (client.right - window.left) * (screen.right - screen.left) / w,
                 (client.bottom - window.top) * (screen.bottom - screen.top) / h );
        OffsetRect( &place, screen.left - visible.left, screen.top - visible.top );
        /* (v01.65) a frame with the screen's points already is never made larger: a game that changed to 1920x1080 frames
         * before its 800x600 mode sent 3456x1944 ones, 52 MiB of shared memory that stayed until it ended */
        if (width >= PS4_DISPLAY_WIDTH && height >= PS4_DISPLAY_HEIGHT &&
            (place.right - place.left > width || place.bottom - place.top > height)) return FALSE;
    }
    else
    {
        /* the screen's own mode: only a frame for all of a window that covers the screen */
        if (hwnd != top || visible.left || visible.top || visible.right != PS4_DISPLAY_WIDTH ||
            visible.bottom != PS4_DISPLAY_HEIGHT || width > PS4_DISPLAY_WIDTH || height > PS4_DISPLAY_HEIGHT ||
            (width == PS4_DISPLAY_WIDTH && height == PS4_DISPLAY_HEIGHT)) return FALSE;
        if (!NtUserGetClientRect( hwnd, &client, dpi ) || client.right != visible.right || client.bottom != visible.bottom)
            return FALSE;
        w = min( PS4_DISPLAY_WIDTH, PS4_DISPLAY_HEIGHT * width / height );
        h = max( 1, min( PS4_DISPLAY_HEIGHT, PS4_DISPLAY_WIDTH * height / width ) );
        SetRect( &place, 0, 0, w, h );
        OffsetRect( &place, (PS4_DISPLAY_WIDTH - w) / 2, (PS4_DISPLAY_HEIGHT - h) / 2 );
    }

    OffsetRect( &visible, -visible.left, -visible.top );
    msg->width  = visible.right;
    msg->height = visible.bottom;
    /* a window over all of the screen whose picture leaves out no more than the black at the sides: the whole screen,
     * which the desktop shows without drawing it; else the picture alone */
    if (visible.right == PS4_DISPLAY_WIDTH && visible.bottom == PS4_DISPLAY_HEIGHT &&
        (place.right - place.left >= PS4_DISPLAY_WIDTH - 2 || place.bottom - place.top >= PS4_DISPLAY_HEIGHT - 2) &&
        place.left >= 0 && place.top >= 0 && place.right <= visible.right && place.bottom <= visible.bottom)
    {
        msg->right  = visible.right;
        msg->bottom = visible.bottom;
    }
    else
    {
        /* (one that reaches past the window: left as it is, a rare thing) */
        if (place.left < 0 || place.top < 0 || place.right > visible.right || place.bottom > visible.bottom) return FALSE;
        msg->left   = place.left;
        msg->top    = place.top;
        msg->right  = place.right;
        msg->bottom = place.bottom;
        OffsetRect( &place, -place.left, -place.top );
        if (msg->right <= msg->left || msg->bottom <= msg->top) return FALSE;
    }
    if (place.right - place.left == width && place.bottom - place.top == height && !place.left && !place.top &&
        msg->right - msg->left == width && msg->bottom - msg->top == height) return TRUE;  /* (its size after all) */
    msg->client_left   = place.left;
    msg->client_top    = place.top;
    msg->client_right  = place.right;
    msg->client_bottom = place.bottom;
    msg->flags |= FRAME_SCALED;
    return TRUE;
}

/* The message for a frame of a window's client area: where it is in the top-level window it is in; FALSE: nothing of
 * it shows */
static BOOL frame_message( struct ps4_display_header *header, HWND hwnd, unsigned width, unsigned height, int bgra )
{
    struct ps4_display_header msg = { .type = PS4_DISPLAY_PIXELS };
    RECT window, client;
    HWND top;
    UINT dpi;

    if (!(top = NtUserGetAncestor( hwnd, GA_ROOT ))) return FALSE;

    /* where its client area is in the top-level window's surface (its whole window: wineps4.drv's surfaces are) */
    dpi = NtUserGetDpiForWindow( hwnd );
    msg.hwnd = (UINT_PTR)top;
    msg.flags = PS4_PIXELS_FRAME | (bgra ? 0 : PS4_PIXELS_RGBA);
    msg.caption_left = 1;  /* (v01.56: one frame) */
    if (width && height && scaled_message( &msg, hwnd, top, dpi, width, height ))
    {
        *header = msg;
        return TRUE;
    }
    msg.left = msg.top = msg.right = msg.bottom = 0;
    if (!NtUserGetWindowRect( top, &window, dpi ) || !NtUserGetClientRect( hwnd, &client, dpi )) return FALSE;
    NtUserMapWindowPoints( hwnd, 0, (POINT *)&client, 2, dpi );
    msg.width  = window.right - window.left;
    msg.height = window.bottom - window.top;
    msg.left   = max( client.left - window.left, 0 );
    msg.top    = max( client.top - window.top, 0 );
    msg.right  = min( msg.left + (int)width, msg.width );
    msg.bottom = min( msg.top + (int)height, msg.height );
    if (msg.right <= msg.left || msg.bottom <= msg.top) return FALSE;
    /* Only a complete top-level presentation. Child surfaces and GDI dirty rectangles
     * must keep their original position and size. */
    if (hwnd == top && !window.left && !window.top && window.right == PS4_DISPLAY_WIDTH &&
        window.bottom == PS4_DISPLAY_HEIGHT && !client.left && !client.top &&
        client.right == window.right && client.bottom == window.bottom &&
        width <= PS4_DISPLAY_WIDTH && height <= PS4_DISPLAY_HEIGHT &&
        (width < PS4_DISPLAY_WIDTH || height < PS4_DISPLAY_HEIGHT))
        msg.flags |= PS4_PIXELS_FIT;
    *header = msg;
    return TRUE;
}

/* A frame for a window's client area (Vulkan's above, OpenGL's: opengl.c), sent to the desktop as pixels of the
 * top-level window it is in; rows top-down, row_bytes apart */
void ps4drv_present_pixels( HWND hwnd, const void *pixels, unsigned width, unsigned height, unsigned row_bytes, int bgra )
{
    struct ps4_display_header msg;

    ps4_frame_presented();
    if (!frame_message( &msg, hwnd, width, height, bgra )) return;
    /* Multiple swapchains share the mapping and socket queue. Keep the mapping alive
     * through notification (including send failure) and reserve one producer at a time. */
    pthread_mutex_lock( &present_lock );
    if (!shm_frame( &msg, pixels, row_bytes, width, height, FALSE ) && !queue_frame( &msg, pixels, row_bytes, width, height ))
    {
        if (msg.flags & FRAME_SCALED)
        {
            const int cols = msg.right - msg.left, rows = msg.bottom - msg.top;
            const RECT place = scaled_place( &msg );
            uint32_t *bits = malloc( (size_t)cols * rows * 4 );

            msg.flags &= ~FRAME_SCALED;
            msg.client_left = msg.client_top = msg.client_right = msg.client_bottom = 0;
            if (bits && scale_frame( bits, cols, rows, &place, pixels, row_bytes, width, height, FALSE ))
                ps4drv_send_frame( &msg, bits, cols * 4 );
            free( bits );
        }
        else ps4drv_send_frame( &msg, pixels, row_bytes );
    }
    pthread_mutex_unlock( &present_lock );
}

/* (v01.57) GDI's changed pixels of a window through the same memory: a program that draws each frame with GDI (or with
 * DirectDraw, SDL or a GDI video renderer, which end in it) wrote it into the desktop's socket a row at a time, 1080
 * writes for a whole screen, and waited until the desktop had read them all. bits: the window's surface, stride bytes
 * a row. FALSE: not taken (send it through the socket): small, or a presented frame is under way, or the desktop
 * doesn't read. WINEPS4_GDI_SHM=0 (Settings > Diagnostics): the socket. */
BOOL ps4drv_flush_pixels( const struct ps4_display_header *msg, const void *bits, UINT stride )
{
    static int on = -1;
    BOOL ret;

    if ((size_t)(msg->right - msg->left) * (msg->bottom - msg->top) < 128 * 128) return FALSE;
    if (on < 0)
    {
        const char *setting = getenv( "WINEPS4_GDI_SHM" );
        on = !setting || strcmp( setting, "0" );
    }
    if (!on || pthread_mutex_trylock( &present_lock )) return FALSE;
    ret = shm_frame( msg, (const char *)bits + (size_t)msg->top * stride + msg->left * 4, stride, 0, 0, TRUE );
    pthread_mutex_unlock( &present_lock );
    return ret;
}

#ifndef WINEPS4_LITE
/* (v01.56) Until the desktop has put the frame just sent on the screen: a program that draws with VSync then gives one
 * frame for each refresh, none is replaced before it was seen, and a program that is ahead waits as with a PC's
 * screen. (Without it nothing on the way waited for a refresh: only the program's own or DXVK's frame rate limit,
 * whose clock isn't the display's.) After the frame is sent and not before the next one: the program's next present
 * waits for this too, so one frame less is under way and what is played answers a refresh sooner. A desktop that shows
 * something else takes no frames: after 50 ms the program goes on without waiting, until one is taken again. */
static void wait_shown(void)
{
    static BOOL gave_up;
    static uint32_t seen;
    const struct ps4_frame_shm *h = shm_frames.head;
    struct timespec start, now;

    if (!h || (int)(h->shown - shm_frames.count) >= 0) return;
    if (gave_up && h->shown == seen) return;
    gave_up = FALSE;
    clock_gettime( CLOCK_MONOTONIC, &start );
    while ((int)(h->shown - shm_frames.count) < 0)
    {
        usleep( 500 );
        clock_gettime( CLOCK_MONOTONIC, &now );
        if ((now.tv_sec - start.tv_sec) * 1000 + (now.tv_nsec - start.tv_nsec) / 1000000 >= 50)
        {
            gave_up = TRUE;
            seen = h->shown;
            break;
        }
    }
}

/* (v01.56) Settings > Diagnostics > Frames overlap (WINEPS4_FRAMES_OVERLAP=0: the present waits for the GPU and copies
 * the frame itself, as before). The GPU stood still from the end of a frame until the program's thread had woken, copied
 * the frame (8 MiB, some 3 ms) and handed over the next one's work. */
static int begin_frame( struct ps4kit_window_frame *frame )
{
    HWND hwnd = surface_window( frame->surface );

    if (!shm_frames_on()) return 0;
    if (!hwnd || !frame_message( (struct ps4_display_header *)frame->app, hwnd, frame->width, frame->height, frame->bgra ))
        ((struct ps4_display_header *)frame->app)->type = 0;  /* (nothing to show) */
    return 1;
}

static void show_frame( struct ps4kit_window_frame *frame )
{
    const struct ps4_display_header *msg = (const struct ps4_display_header *)frame->app;

    if (!msg->type) return;
    ps4_frame_presented();
    pthread_mutex_lock( &present_lock );
    if (!shm_frame( msg, frame->pixels, frame->row_bytes, frame->width, frame->height, FALSE ))
        queue_frame( msg, frame->pixels, frame->row_bytes, frame->width, frame->height );
    if (frame->vsync) wait_shown();  /* (at once for a frame that didn't go through shared memory) */
    pthread_mutex_unlock( &present_lock );
}
#endif

static VkResult PS4DRV_vulkan_surface_create( HWND hwnd, const struct vulkan_instance *instance, VkSurfaceKHR *handle,
                                              struct client_surface **client )
{
    VkHeadlessSurfaceCreateInfoEXT info = { .sType = VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT };
    struct ps4_client_surface *surface;

    TRACE( "%p %p %p %p\n", hwnd, instance, handle, client );

    if (!(surface = client_surface_create( sizeof(*surface), &ps4drv_client_surface_funcs, hwnd )))
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    if (instance->p_vkCreateHeadlessSurfaceEXT( instance->host.instance, &info, NULL /* allocator */, handle ))
    {
        ERR( "Failed to create a headless surface\n" );
        client_surface_release( &surface->client );
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    surface->host = (unsigned long long)*handle;
    pthread_mutex_lock( &surfaces_lock );
    list_add_tail( &surfaces, &surface->entry );
    pthread_mutex_unlock( &surfaces_lock );

    TRACE( "Created surface 0x%s, client %s\n", wine_dbgstr_longlong( *handle ), debugstr_client_surface( &surface->client ) );
    *client = &surface->client;
    return VK_SUCCESS;
}

static VkBool32 PS4DRV_get_physical_device_presentation_support( struct vulkan_physical_device *physical_device,
                                                                 uint32_t index )
{
    return VK_TRUE;
}

static void PS4DRV_map_instance_extensions( struct vulkan_instance_extensions *extensions )
{
    if (extensions->has_VK_KHR_win32_surface) extensions->has_VK_EXT_headless_surface = 1;
    if (extensions->has_VK_EXT_headless_surface) extensions->has_VK_KHR_win32_surface = 1;
}

static void PS4DRV_map_device_extensions( struct vulkan_device_extensions *extensions )
{
    if (extensions->has_VK_KHR_external_memory_win32) extensions->has_VK_KHR_external_memory_fd = 1;
    if (extensions->has_VK_KHR_external_memory_fd) extensions->has_VK_KHR_external_memory_win32 = 1;
    if (extensions->has_VK_KHR_external_semaphore_win32) extensions->has_VK_KHR_external_semaphore_fd = 1;
    if (extensions->has_VK_KHR_external_semaphore_fd) extensions->has_VK_KHR_external_semaphore_win32 = 1;
    if (extensions->has_VK_KHR_external_fence_win32) extensions->has_VK_KHR_external_fence_fd = 1;
    if (extensions->has_VK_KHR_external_fence_fd) extensions->has_VK_KHR_external_fence_win32 = 1;
}

static const struct vulkan_driver_funcs ps4drv_vulkan_driver_funcs =
{
    .p_vulkan_surface_create = PS4DRV_vulkan_surface_create,
    .p_get_physical_device_presentation_support = PS4DRV_get_physical_device_presentation_support,
    .p_map_instance_extensions = PS4DRV_map_instance_extensions,
    .p_map_device_extensions = PS4DRV_map_device_extensions,
};

UINT PS4DRV_VulkanInit( UINT version, void *vulkan_handle, const struct vulkan_driver_funcs **driver_funcs )
{
    if (version != WINE_VULKAN_DRIVER_VERSION)
    {
        ERR( "version mismatch, win32u wants %u but driver has %u\n", version, WINE_VULKAN_DRIVER_VERSION );
        return STATUS_INVALID_PARAMETER;
    }
#ifdef WINEPS4_LITE
    /* WinePS4's image without the GPU's driver (Windows' background programs, launchers): no Vulkan */
    return STATUS_NOT_SUPPORTED;
#else
    const char *log = getenv( "WINEPS4_VULKAN_LOG" ), *overlap = getenv( "WINEPS4_FRAMES_OVERLAP" );

    if (!log || strcmp( log, "0" )) ps4kit_set_log( vulkan_log );
    ps4kit_set_window_present( present_frame );
    if (!overlap || strcmp( overlap, "0" )) ps4kit_set_window_frames( begin_frame, show_frame );
    *driver_funcs = &ps4drv_vulkan_driver_funcs;
    return STATUS_SUCCESS;
#endif
}
