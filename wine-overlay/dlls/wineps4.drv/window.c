/*
 * wineps4.drv: windows (WinePS4)
 *
 * Every top-level window gets a surface of its own; what is drawn on it goes to the desktop when
 * win32u flushes it. Child windows draw on their top-level's surface.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#if 0
#pragma makedep unix
#endif

#include "config.h"

#include <stdlib.h>
#include <string.h>

#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "ps4drv.h"
#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(ps4drv);

static BOOL is_toplevel( HWND hwnd )
{
    HWND desktop = NtUserGetDesktopWindow();
    return hwnd != desktop && NtUserGetAncestor( hwnd, GA_PARENT ) == desktop;
}

/* --- a game's display mode (v01.57) ----------------------------------------------------------------
 *
 * The driver has one display mode, the screen's; win32u offers the usual lower ones too (640x480 to 1680x1050). When a
 * program sets one, win32u goes on in that mode's coordinates and gives the driver the window's place on the screen
 * itself ("raw": 800x600 is 1440x1080 at 240, 0), with all of the screen as the visible rect of a window that covers
 * the mode. The desktop's input is in the screen's coordinates and the server turns it into the mode's. Only the
 * pictures were missing: a Vulkan or OpenGL frame was sent as it was drawn, 800x600 at the top left of the screen (#49),
 * and GDI's, which win32u scales, stood at the left. WINEPS4_SCREEN_SCALE=0 (Settings > Diagnostics > Low resolutions
 * fill the screen): as before. */

BOOL ps4drv_scales(void)
{
    static int on = -1;

    if (on < 0)
    {
        const char *setting = getenv( "WINEPS4_SCREEN_SCALE" );
        on = !setting || strcmp( setting, "0" );
    }
    return on;
}

/* the top-level windows' places, for the frames' threads */
struct window_place
{
    struct window_place *next;
    HWND hwnd;
    RECT visible, window;  /* on the screen */
};
static struct window_place *places;
static pthread_mutex_t places_lock = PTHREAD_MUTEX_INITIALIZER;

static void set_window_place( HWND hwnd, const struct window_rects *rects )
{
    struct window_place *place;

    pthread_mutex_lock( &places_lock );
    for (place = places; place && place->hwnd != hwnd; place = place->next) ;
    if (!place && (place = calloc( 1, sizeof(*place) )))
    {
        place->hwnd = hwnd;
        place->next = places;
        places = place;
    }
    if (place)
    {
        place->visible = rects->visible;
        place->window = rects->window;
    }
    pthread_mutex_unlock( &places_lock );
}

static void forget_window_place( HWND hwnd )
{
    struct window_place **link, *place;

    pthread_mutex_lock( &places_lock );
    for (link = &places; (place = *link); link = &place->next)
    {
        if (place->hwnd != hwnd) continue;
        *link = place->next;
        free( place );
        break;
    }
    pthread_mutex_unlock( &places_lock );
}

/* FALSE: not this process's, or never shown */
BOOL ps4drv_window_place( HWND hwnd, RECT *visible, RECT *window )
{
    struct window_place *place;

    pthread_mutex_lock( &places_lock );
    for (place = places; place && place->hwnd != hwnd; place = place->next) ;
    if (place)
    {
        *visible = place->visible;
        *window = place->window;
    }
    pthread_mutex_unlock( &places_lock );
    return place != NULL;
}

/* a window win32u made larger than it is: one that covers the screen in a mode of another shape (black at its sides) */
static BOOL has_borders( const RECT *visible, const RECT *window )
{
    return ps4drv_scales() && !IsRectEmpty( window ) && visible->left <= window->left && visible->top <= window->top &&
           visible->right >= window->right && visible->bottom >= window->bottom && !EqualRect( visible, window );
}

/* --- surfaces ------------------------------------------------------------------------------------ */

static BOOL ps4_surface_flush( struct window_surface *surface, const RECT *rect, const RECT *dirty,
                               const BITMAPINFO *color_info, const void *color_bits, BOOL shape_changed,
                               const BITMAPINFO *shape_info, const void *shape_bits )
{
    struct ps4_display_header msg = { .type = PS4_DISPLAY_PIXELS, .hwnd = (UINT_PTR)surface->hwnd };
    int width = color_info->bmiHeader.biWidth, height = abs( color_info->bmiHeader.biHeight );
    RECT visible, window;

    if (ps4drv_window_place( surface->hwnd, &visible, &window ) && has_borders( &visible, &window ))
    {
        /* its pixels in the middle of the screen, without what win32u keeps past the window */
        const int x = window.left - visible.left, y = window.top - visible.top;
        const char *bits = color_bits;

        msg.left   = max( rect->left + dirty->left, 0 );
        msg.top    = max( rect->top + dirty->top, 0 );
        msg.right  = min( min( rect->left + dirty->right, width ), window.right - window.left );
        msg.bottom = min( min( rect->top + dirty->bottom, height ), window.bottom - window.top );
        if (msg.left >= msg.right || msg.top >= msg.bottom) return TRUE;
        bits += (size_t)msg.top * width * 4 + msg.left * 4;
        msg.left += x;
        msg.right += x;
        msg.top += y;
        msg.bottom += y;
        msg.width  = visible.right - visible.left;
        msg.height = visible.bottom - visible.top;
        ps4drv_send_frame( &msg, bits, width * 4 );
        return TRUE;
    }

    msg.left   = max( rect->left + dirty->left, 0 );
    msg.top    = max( rect->top + dirty->top, 0 );
    msg.right  = min( rect->left + dirty->right, width );
    msg.bottom = min( rect->top + dirty->bottom, height );
    msg.width  = width;
    msg.height = height;
    if (msg.left >= msg.right || msg.top >= msg.bottom) return TRUE;
    TRACE( "hwnd %p rows %d-%d cols %d-%d\n", surface->hwnd, msg.top, msg.bottom, msg.left, msg.right );
    if (!ps4drv_flush_pixels( &msg, color_bits, width * 4 )) ps4drv_send_rows( &msg, color_bits, width * 4 );
    return TRUE;
}

static void ps4_surface_set_clip( struct window_surface *surface, const RECT *rects, UINT count )
{
}

static void ps4_surface_destroy( struct window_surface *surface )
{
}

static const struct window_surface_funcs ps4_surface_funcs =
{
    ps4_surface_set_clip,
    ps4_surface_flush,
    ps4_surface_destroy
};

BOOL PS4DRV_CreateWindowSurface( HWND hwnd, BOOL layered, const RECT *surface_rect,
                                 struct window_surface **surface )
{
    char buffer[FIELD_OFFSET( BITMAPINFO, bmiColors[256] )];
    BITMAPINFO *info = (BITMAPINFO *)buffer;
    struct window_surface *previous = *surface;
    int width = surface_rect->right - surface_rect->left, height = surface_rect->bottom - surface_rect->top;

    TRACE( "hwnd %p layered %u rect %s\n", hwnd, layered, wine_dbgstr_rect( surface_rect ));

    /* the same size as before (create_window_surface passes it only then) */
    if (previous && previous->funcs == &ps4_surface_funcs) return TRUE;
    if (previous) window_surface_release( previous );
    *surface = NULL;
    /* the desktop window, message-only windows: nothing to show */
    if (!is_toplevel( hwnd )) return TRUE;

    memset( info, 0, sizeof(*info) );
    info->bmiHeader.biSize        = sizeof(info->bmiHeader);
    info->bmiHeader.biWidth       = width;
    info->bmiHeader.biHeight      = -height;  /* top-down */
    info->bmiHeader.biPlanes      = 1;
    info->bmiHeader.biBitCount    = 32;
    info->bmiHeader.biSizeImage   = width * height * 4;
    info->bmiHeader.biCompression = BI_RGB;
    *surface = window_surface_create( sizeof(**surface), &ps4_surface_funcs, hwnd, surface_rect, info, 0 );
    return TRUE;
}

/* --- windows ------------------------------------------------------------------------------------- */

static void send_title( HWND hwnd, const WCHAR *text )
{
    struct ps4_display_header msg = { .type = PS4_DISPLAY_TITLE, .hwnd = (UINT_PTR)hwnd };
    WCHAR buffer[256];
    char utf8[1024];
    DWORD len = 0;

    if (!text)
    {
        NtUserInternalGetWindowText( hwnd, buffer, ARRAY_SIZE(buffer) );
        text = buffer;
    }
    RtlUnicodeToUTF8N( utf8, sizeof(utf8) - 1, &len, text, wcslen( text ) * sizeof(WCHAR) );
    ps4drv_send( &msg, utf8, len );
}

void PS4DRV_WindowPosChanged( HWND hwnd, HWND insert_after, HWND owner_hint, UINT swp_flags,
                              const struct window_rects *new_rects, struct window_surface *surface )
{
    struct ps4_display_header msg = { .type = PS4_DISPLAY_WINDOW, .hwnd = (UINT_PTR)hwnd };
    DWORD style, ex_style;

    TRACE( "hwnd %p rects %s flags %08x surface %p\n", hwnd, debugstr_window_rects( new_rects ), swp_flags, surface );
    if (!is_toplevel( hwnd )) return;
    set_window_place( hwnd, new_rects );

    style = NtUserGetWindowLongW( hwnd, GWL_STYLE );
    ex_style = NtUserGetWindowLongW( hwnd, GWL_EXSTYLE );
    if ((style & WS_VISIBLE) && surface) msg.flags |= PS4_WINDOW_VISIBLE;
    if (ex_style & WS_EX_TOPMOST) msg.flags |= PS4_WINDOW_TOPMOST;
    if (ex_style & WS_EX_LAYERED) msg.flags |= PS4_WINDOW_LAYERED;
    /* no taskbar button, as Windows has it: tool windows and owned ones (menus, tooltips, dialogs),
     * unless the program asks for one; a window drawing its own frame (an installer's, Steam's) has one */
    if (!(ex_style & WS_EX_APPWINDOW) && ((ex_style & WS_EX_TOOLWINDOW) || NtUserGetWindowRelative( hwnd, GW_OWNER )))
        msg.flags |= PS4_WINDOW_POPUP;
    if (style & WS_MAXIMIZE) msg.flags |= PS4_WINDOW_MAXIMIZED;
    if (style & WS_MINIMIZE) msg.flags |= PS4_WINDOW_MINIMIZED;
    if (style & WS_MINIMIZEBOX) msg.flags |= PS4_WINDOW_CAN_MINIMIZE;
    if (style & WS_MAXIMIZEBOX) msg.flags |= PS4_WINDOW_CAN_MAXIMIZE;
    msg.left   = new_rects->visible.left;
    msg.top    = new_rects->visible.top;
    msg.right  = new_rects->visible.right;
    msg.bottom = new_rects->visible.bottom;
    msg.client_left   = new_rects->client.left;
    msg.client_top    = new_rects->client.top;
    msg.client_right  = new_rects->client.right;
    msg.client_bottom = new_rects->client.bottom;
    /* the title bar Windows draws, when the program left it to Windows (not one that draws its own
     * over it, as browsers do: their client area takes the window's top) */
    if ((style & WS_CAPTION) == WS_CAPTION && !(style & WS_MINIMIZE))
    {
        TITLEBARINFO info = { .cbSize = sizeof(info) };

        if (NtUserGetTitleBarInfo( hwnd, &info ) && !(info.rgstate[0] & STATE_SYSTEM_INVISIBLE) &&
            info.rcTitleBar.bottom > info.rcTitleBar.top && new_rects->client.top >= info.rcTitleBar.bottom)
        {
            msg.flags |= PS4_WINDOW_CAPTION;
            msg.caption_left   = info.rcTitleBar.left;
            msg.caption_top    = info.rcTitleBar.top;
            msg.caption_right  = info.rcTitleBar.right;
            msg.caption_bottom = info.rcTitleBar.bottom;
        }
    }
    if (surface)
    {
        msg.width  = surface->rect.right - surface->rect.left;
        msg.height = surface->rect.bottom - surface->rect.top;
        if (has_borders( &new_rects->visible, &new_rects->window ))
        {
            msg.width  = new_rects->visible.right - new_rects->visible.left;
            msg.height = new_rects->visible.bottom - new_rects->visible.top;
        }
    }
    if (swp_flags & SWP_SHOWWINDOW) send_title( hwnd, NULL );
    ps4drv_send( &msg, NULL, 0 );
}

void PS4DRV_SetWindowText( HWND hwnd, LPCWSTR text )
{
    if (is_toplevel( hwnd )) send_title( hwnd, text );
}

void PS4DRV_ActivateWindow( HWND hwnd, HWND previous )
{
    struct ps4_display_header msg = { .type = PS4_DISPLAY_RAISE, .hwnd = (UINT_PTR)hwnd };
    const char *env = getenv( "WINEPS4_WINDOW_ORDER" );

    if (!is_toplevel( hwnd )) return;
    /* (v01.62) to the top in wineserver too, its dialogs over it: win32u leaves that to a PC's window manager, so
     * the window that showed on top here was under others there, and they got its clicks */
    if ((!env || strcmp( env, "0" )) && !(NtUserGetWindowLongW( hwnd, GWL_STYLE ) & WS_MINIMIZE))
        NtUserSetWindowPos( hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE );
    ps4drv_send( &msg, NULL, 0 );
}

/* WinePS4's own command from the desktop's taskbar: the window to the front, restored if it was
 * minimized (0: done; -1: Windows' own handling) */
LRESULT PS4DRV_SysCommand( HWND hwnd, WPARAM wparam, LPARAM lparam, const POINT *pos )
{
    if ((wparam & 0xfff0) != PS4_SC_ACTIVATE) return -1;
    if (NtUserGetWindowLongW( hwnd, GWL_STYLE ) & WS_MINIMIZE) NtUserShowWindow( hwnd, SW_RESTORE );
    NtUserSetForegroundWindow( hwnd );
    return 0;
}

/* --- text: the desktop opens the PS4's keyboard for a text field clicked -------------------------- */

static void send_text( HWND hwnd, UINT flags, const RECT *caret )
{
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static struct ps4_display_header last;
    struct ps4_display_header msg = { .type = PS4_DISPLAY_TEXT, .hwnd = (UINT_PTR)hwnd, .flags = flags };
    BOOL same;

    if (caret)
    {
        msg.left   = caret->left;
        msg.top    = caret->top;
        msg.right  = caret->right;
        msg.bottom = caret->bottom;
    }
    /* (edit boxes show their caret again after each paint: once is enough) */
    pthread_mutex_lock( &lock );
    same = last.type && last.hwnd == msg.hwnd && last.flags == msg.flags && last.left == msg.left &&
           last.top == msg.top && last.right == msg.right && last.bottom == msg.bottom;
    last = msg;
    pthread_mutex_unlock( &lock );
    if (!same) ps4drv_send( &msg, NULL, 0 );
}

/* a caret shown or moved (win32u: the IME's composition window follows it): hwnd is its top-level
 * window, rect on the screen */
BOOL PS4DRV_SetIMECompositionRect( HWND hwnd, RECT rect )
{
    send_text( hwnd, PS4_TEXT_CARET, &rect );
    return TRUE;
}

/* msctf's (PS4_TEXT_STATUS): the field Chromium's text services focus now */
void PS4DRV_NotifyIMEStatus( HWND hwnd, UINT status )
{
    if ((status & ~0xff) != PS4_TEXT_STATUS) return;  /* imm32's: the IME opened or closed */
    if (hwnd) hwnd = NtUserGetAncestor( hwnd, GA_ROOT );
    send_text( hwnd, status & (PS4_TEXT_FIELD | PS4_TEXT_PASSWORD), NULL );
}

void PS4DRV_DestroyWindow( HWND hwnd )
{
    struct ps4_display_header msg = { .type = PS4_DISPLAY_DESTROY, .hwnd = (UINT_PTR)hwnd };
    forget_window_place( hwnd );
    if (is_toplevel( hwnd )) ps4drv_send( &msg, NULL, 0 );
}
