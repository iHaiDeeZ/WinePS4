/*
 * wineps4.drv's OpenGL (WinePS4): programs' OpenGL on the PS4's GPU through Mesa's Zink (OpenGL on Vulkan) on RADV,
 * both linked into the app (wineps4.bin; wineps4-lite.bin has neither), shown in their windows on the desktop
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * win32u does the OpenGL itself on EGL (dlls/win32u/opengl.c): pixel formats from the EGL configs, contexts,
 * pbuffers. This driver gives it a platform and window surfaces. A program's process has no screen of its own, so
 * the platform is Mesa's surfaceless one (EGL_PLATFORM_SURFACELESS_MESA: OrbisWeb's patch has it find Zink when the
 * PS4 has no DRM device), and a window's surface is an EGL pbuffer the size of its client area; each SwapBuffers
 * reads the finished frame back and sends it to the desktop as the window's pixels, as vulkan.c does for Vulkan
 * swapchains. Before v00.74 there was no driver: GLUT and other OpenGL programs failed to make a context, and
 * Windows told them "The handle is invalid" (Worms Ultimate Mayhem's launcher).
 */

#if 0
#pragma makedep unix
#endif

#include "config.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "ps4drv.h"
#include "wine/debug.h"
#include "wine/opengl_driver.h"

WINE_DEFAULT_DEBUG_CHANNEL(wgl);

#ifdef SONAME_LIBEGL

#ifndef GL_PACK_INVERT_MESA
#define GL_PACK_INVERT_MESA 0x8758
#endif

static const struct egl_platform *egl;
static const struct opengl_funcs *funcs;
static const struct opengl_drawable_funcs ps4drv_drawable_funcs;

struct ps4_gl_drawable
{
    struct opengl_drawable base;
    int                    width, height;  /* the pbuffer's */
    unsigned char         *pixels;         /* the frame read back (rows bottom-up, as OpenGL has them) */
    size_t                 pixels_size;
    int                    upright;        /* (v01.65) Mesa turns the frame while it reads it: 1; -1: not known yet */
    unsigned char         *row;            /* one row, for turning the frame upright */
    struct timespec        last_swap;      /* (pacing to 60 frames a second with a swap interval) */
};

static struct ps4_gl_drawable *impl_from_opengl_drawable( struct opengl_drawable *base )
{
    return CONTAINING_RECORD( base, struct ps4_gl_drawable, base );
}

static EGLConfig egl_config_for_format( int format )
{
    return egl->configs[(format - 1) % egl->config_count];
}

/* the window's client area, at least 1 x 1 */
static void client_size( HWND hwnd, int *width, int *height )
{
    RECT rect = {0};

    NtUserGetClientRect( hwnd, &rect, NtUserGetDpiForWindow( hwnd ) );
    *width = max( rect.right - rect.left, 1 );
    *height = max( rect.bottom - rect.top, 1 );
}

static EGLSurface create_pbuffer( int format, int width, int height )
{
    const EGLint attribs[] = { EGL_WIDTH, width, EGL_HEIGHT, height, EGL_NONE };
    EGLSurface surface = funcs->p_eglCreatePbufferSurface( egl->display, egl_config_for_format( format ), attribs );

    if (!surface) ERR( "no %dx%d pbuffer for format %d (EGL error %#x)\n", width, height, format, funcs->p_eglGetError() );
    return surface;
}

/* --- the window's client surface: the frames go to the desktop in swap, nothing to do here --------- */

static void ps4drv_gl_client_destroy( struct client_surface *client ) {}
static void ps4drv_gl_client_detach( struct client_surface *client ) {}
static void ps4drv_gl_client_update( struct client_surface *client ) {}
static void ps4drv_gl_client_present( struct client_surface *client, HDC hdc ) {}

static const struct client_surface_funcs ps4drv_gl_client_funcs =
{
    .destroy = ps4drv_gl_client_destroy,
    .detach = ps4drv_gl_client_detach,
    .update = ps4drv_gl_client_update,
    .present = ps4drv_gl_client_present,
};

/* --- window drawables --------------------------------------------------------------------------- */

static void ps4drv_drawable_destroy( struct opengl_drawable *base )
{
    struct ps4_gl_drawable *gl = impl_from_opengl_drawable( base );

    TRACE( "%s\n", debugstr_opengl_drawable( base ) );
    free( gl->pixels );
    free( gl->row );
}

/* the window's size changed: a new pbuffer of the new size, current where the old one was */
static void ps4drv_drawable_resize( struct ps4_gl_drawable *gl )
{
    EGLSurface old = gl->base.surface, surface;
    int width, height;
    EGLContext context;

    client_size( gl->base.client->hwnd, &width, &height );
    if (width == gl->width && height == gl->height) return;
    if (!(surface = create_pbuffer( gl->base.format, width, height ))) return;

    TRACE( "%s: %dx%d -> %dx%d\n", debugstr_opengl_drawable( &gl->base ), gl->width, gl->height, width, height );
    context = funcs->p_eglGetCurrentContext();
    if (context && (funcs->p_eglGetCurrentSurface( EGL_DRAW ) == old || funcs->p_eglGetCurrentSurface( EGL_READ ) == old))
    {
        EGLSurface draw = funcs->p_eglGetCurrentSurface( EGL_DRAW ), read = funcs->p_eglGetCurrentSurface( EGL_READ );
        if (draw == old) draw = surface;
        if (read == old) read = surface;
        funcs->p_eglMakeCurrent( egl->display, draw, read, context );
    }
    gl->base.surface = surface;
    gl->width = width;
    gl->height = height;
    if (old) funcs->p_eglDestroySurface( egl->display, old );
}

static void ps4drv_drawable_flush( struct opengl_drawable *base, UINT flags )
{
    struct ps4_gl_drawable *gl = impl_from_opengl_drawable( base );

    TRACE( "%s, flags %#x\n", debugstr_opengl_drawable( base ), flags );
    if (flags & GL_FLUSH_UPDATED) ps4drv_drawable_resize( gl );
}

/* the frame drawn into the pbuffer, read back (the default framebuffer, whatever the program left bound) and sent
 * to the desktop upright */
static BOOL ps4drv_drawable_swap( struct opengl_drawable *base )
{
    struct ps4_gl_drawable *gl = impl_from_opengl_drawable( base );
    const size_t row_bytes = (size_t)gl->width * 4, size = row_bytes * gl->height;
    GLint read_fbo = 0, pack_buffer = 0, alignment = 4, row_length = 0, skip_rows = 0, skip_pixels = 0, read_buffer = 0, invert = 0;
    int y;

    if (!gl->width || !gl->height) return TRUE;
    if (gl->pixels_size < size)
    {
        unsigned char *pixels = realloc( gl->pixels, size ), *row = realloc( gl->row, row_bytes );
        if (pixels) gl->pixels = pixels;
        if (row) gl->row = row;
        if (!pixels || !row) return TRUE;
        gl->pixels_size = size;
    }

    /* (v01.65) not in OpenGL ES, which has no such state. WINEPS4_GL_PACK_INVERT=0: turned here, row by row, as before */
    if (gl->upright < 0)
    {
        const char *env = getenv( "WINEPS4_GL_PACK_INVERT" ), *version = (const char *)funcs->p_glGetString( GL_VERSION );
        gl->upright = !(env && !strcmp( env, "0" )) && version && strncmp( version, "OpenGL ES", 9 );
    }

    funcs->p_glGetIntegerv( GL_READ_FRAMEBUFFER_BINDING, &read_fbo );
    funcs->p_glGetIntegerv( GL_PIXEL_PACK_BUFFER_BINDING, &pack_buffer );
    funcs->p_glGetIntegerv( GL_PACK_ALIGNMENT, &alignment );
    funcs->p_glGetIntegerv( GL_PACK_ROW_LENGTH, &row_length );
    funcs->p_glGetIntegerv( GL_PACK_SKIP_ROWS, &skip_rows );
    funcs->p_glGetIntegerv( GL_PACK_SKIP_PIXELS, &skip_pixels );
    if (gl->upright) funcs->p_glGetIntegerv( GL_PACK_INVERT_MESA, &invert );
    if (read_fbo) funcs->p_glBindFramebuffer( GL_READ_FRAMEBUFFER, 0 );
    /* (v01.65: the default framebuffer's own. The program's framebuffer's was put back into this one, an OpenGL error at each
     * frame that the program could see) */
    funcs->p_glGetIntegerv( GL_READ_BUFFER, &read_buffer );
    if (pack_buffer) funcs->p_glBindBuffer( GL_PIXEL_PACK_BUFFER, 0 );
    funcs->p_glPixelStorei( GL_PACK_ALIGNMENT, 4 );
    funcs->p_glPixelStorei( GL_PACK_ROW_LENGTH, 0 );
    funcs->p_glPixelStorei( GL_PACK_SKIP_ROWS, 0 );
    funcs->p_glPixelStorei( GL_PACK_SKIP_PIXELS, 0 );
    if (gl->upright) funcs->p_glPixelStorei( GL_PACK_INVERT_MESA, GL_TRUE );
    funcs->p_glReadBuffer( GL_BACK );
    funcs->p_glReadPixels( 0, 0, gl->width, gl->height, GL_BGRA, GL_UNSIGNED_BYTE, gl->pixels );
    funcs->p_glReadBuffer( read_buffer );
    if (gl->upright) funcs->p_glPixelStorei( GL_PACK_INVERT_MESA, invert );
    funcs->p_glPixelStorei( GL_PACK_ALIGNMENT, alignment );
    funcs->p_glPixelStorei( GL_PACK_ROW_LENGTH, row_length );
    funcs->p_glPixelStorei( GL_PACK_SKIP_ROWS, skip_rows );
    funcs->p_glPixelStorei( GL_PACK_SKIP_PIXELS, skip_pixels );
    if (pack_buffer) funcs->p_glBindBuffer( GL_PIXEL_PACK_BUFFER, pack_buffer );
    if (read_fbo) funcs->p_glBindFramebuffer( GL_READ_FRAMEBUFFER, read_fbo );

    for (y = 0; !gl->upright && y < gl->height / 2; y++)  /* (OpenGL's rows are bottom-up) */
    {
        unsigned char *top = gl->pixels + (size_t)y * row_bytes, *bottom = gl->pixels + (size_t)(gl->height - 1 - y) * row_bytes;
        memcpy( gl->row, top, row_bytes );
        memcpy( top, bottom, row_bytes );
        memcpy( bottom, gl->row, row_bytes );
    }
    ps4drv_present_pixels( base->client->hwnd, gl->pixels, gl->width, gl->height, row_bytes, 1 /* BGRA */ );

    /* a swap interval: no faster than the desktop's 60 frames a second (the pbuffer has no vertical blank) */
    if (base->interval)
    {
        struct timespec now, wait = { 0, 0 };
        long long since;

        clock_gettime( CLOCK_MONOTONIC, &now );
        since = (now.tv_sec - gl->last_swap.tv_sec) * 1000000000ll + (now.tv_nsec - gl->last_swap.tv_nsec);
        if (since >= 0 && since < 16666667)
        {
            wait.tv_nsec = 16666667 - since;
            nanosleep( &wait, NULL );
            clock_gettime( CLOCK_MONOTONIC, &now );
        }
        gl->last_swap = now;
    }
    return TRUE;
}

static const struct opengl_drawable_funcs ps4drv_drawable_funcs =
{
    .destroy = ps4drv_drawable_destroy,
    .flush = ps4drv_drawable_flush,
    .swap = ps4drv_drawable_swap,
};

static BOOL ps4drv_surface_create( HWND hwnd, int format, struct opengl_drawable **drawable )
{
    struct opengl_drawable *previous;
    struct client_surface *client;
    struct ps4_gl_drawable *gl;

    TRACE( "hwnd %p, format %d\n", hwnd, format );

    if ((previous = *drawable) && previous->format == format) return TRUE;

    if (!(client = client_surface_create( sizeof(*client), &ps4drv_gl_client_funcs, hwnd ))) return FALSE;
    gl = opengl_drawable_create( sizeof(*gl), &ps4drv_drawable_funcs, format, client );
    client_surface_release( client );
    if (!gl) return FALSE;
    gl->upright = -1;
    /* (a pbuffer has its back buffer only: the front one is it too) */
    gl->base.buffer_map[0] = GL_BACK_LEFT;
    gl->base.buffer_map[1] = GL_BACK_RIGHT;
    gl->base.buffer_map[GL_FRONT - GL_FRONT_LEFT] = GL_BACK;
    gl->base.buffer_map[GL_FRONT_AND_BACK - GL_FRONT_LEFT] = GL_BACK;

    client_size( hwnd, &gl->width, &gl->height );
    if (!(gl->base.surface = create_pbuffer( format, gl->width, gl->height )))
    {
        opengl_drawable_release( &gl->base );
        return FALSE;
    }

    TRACE( "created %s, a %dx%d pbuffer %p\n", debugstr_opengl_drawable( &gl->base ), gl->width, gl->height, gl->base.surface );
    if (previous) opengl_drawable_release( previous );
    *drawable = &gl->base;
    return TRUE;
}

static void ps4drv_init_egl_platform( struct egl_platform *platform )
{
    platform->type = EGL_PLATFORM_SURFACELESS_MESA;
    platform->native_display = 0;
    platform->force_pbuffer_formats = TRUE;
    egl = platform;
}

static struct opengl_driver_funcs ps4drv_driver_funcs =
{
    .p_init_egl_platform = ps4drv_init_egl_platform,
    .p_surface_create = ps4drv_surface_create,
};

UINT PS4DRV_OpenGLInit( UINT version, const struct opengl_funcs *opengl_funcs, const struct opengl_driver_funcs **driver_funcs )
{
    if (version != WINE_OPENGL_DRIVER_VERSION)
    {
        ERR( "version mismatch, opengl32 wants %u but driver has %u\n", version, WINE_OPENGL_DRIVER_VERSION );
        return STATUS_INVALID_PARAMETER;
    }
    /* (no EGL: wineps4-lite.bin, or Mesa did not start) */
    if (!opengl_funcs->egl_handle) return STATUS_NOT_SUPPORTED;
    funcs = opengl_funcs;

    /* the rest is win32u's own EGL driver: pixel formats, contexts, pbuffers */
    ps4drv_driver_funcs.p_get_proc_address = (*driver_funcs)->p_get_proc_address;
    ps4drv_driver_funcs.p_init_pixel_formats = (*driver_funcs)->p_init_pixel_formats;
    ps4drv_driver_funcs.p_describe_pixel_format = (*driver_funcs)->p_describe_pixel_format;
    ps4drv_driver_funcs.p_init_wgl_extensions = (*driver_funcs)->p_init_wgl_extensions;
    ps4drv_driver_funcs.p_pbuffer_create = (*driver_funcs)->p_pbuffer_create;
    ps4drv_driver_funcs.p_pbuffer_updated = (*driver_funcs)->p_pbuffer_updated;
    ps4drv_driver_funcs.p_pbuffer_bind = (*driver_funcs)->p_pbuffer_bind;
    ps4drv_driver_funcs.p_context_create = (*driver_funcs)->p_context_create;
    ps4drv_driver_funcs.p_context_destroy = (*driver_funcs)->p_context_destroy;
    ps4drv_driver_funcs.p_make_current = (*driver_funcs)->p_make_current;

    *driver_funcs = &ps4drv_driver_funcs;
    return STATUS_SUCCESS;
}

#else /* SONAME_LIBEGL */

UINT PS4DRV_OpenGLInit( UINT version, const struct opengl_funcs *opengl_funcs, const struct opengl_driver_funcs **driver_funcs )
{
    return STATUS_NOT_IMPLEMENTED;
}

#endif /* SONAME_LIBEGL */
