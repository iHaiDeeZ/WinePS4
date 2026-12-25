/*
 * wineps4.drv Unix side (WinePS4)
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#ifndef __WINE_PS4DRV_H
#define __WINE_PS4DRV_H

#ifndef __WINE_CONFIG_H
# error You must include config.h to use this header
#endif

#include <pthread.h>
#include "windef.h"
#include "winbase.h"
#include "ntgdi.h"
#include "ntuser.h"
#include "wine/gdi_driver.h"

#include "unixlib.h"
#include "ps4_display.h"

/* display.c */
extern UINT PS4DRV_UpdateDisplayDevices( const struct gdi_device_manager *manager, void *param );

/* cursor.c */
extern void PS4DRV_SetCursor( HWND hwnd, HCURSOR handle );
extern void PS4DRV_DestroyCursorIcon( HCURSOR handle );

/* window.c */
extern BOOL PS4DRV_CreateWindowSurface( HWND hwnd, BOOL layered, const RECT *surface_rect,
                                        struct window_surface **surface );
extern void PS4DRV_WindowPosChanged( HWND hwnd, HWND insert_after, HWND owner_hint, UINT swp_flags,
                                     const struct window_rects *new_rects, struct window_surface *surface );
extern void PS4DRV_DestroyWindow( HWND hwnd );
extern BOOL ps4drv_scales(void);
extern BOOL ps4drv_window_place( HWND hwnd, RECT *visible, RECT *window );
extern void PS4DRV_SetWindowText( HWND hwnd, LPCWSTR text );
extern void PS4DRV_ActivateWindow( HWND hwnd, HWND previous );
extern LRESULT PS4DRV_SysCommand( HWND hwnd, WPARAM wparam, LPARAM lparam, const POINT *pos );
extern BOOL PS4DRV_SetIMECompositionRect( HWND hwnd, RECT rect );
extern void PS4DRV_NotifyIMEStatus( HWND hwnd, UINT status );

/* vulkan.c */
struct vulkan_driver_funcs;
extern UINT PS4DRV_VulkanInit( UINT version, void *vulkan_handle, const struct vulkan_driver_funcs **driver_funcs );
extern BOOL ps4drv_flush_pixels( const struct ps4_display_header *msg, const void *bits, UINT stride );
extern void ps4drv_present_pixels( HWND hwnd, const void *pixels, unsigned width, unsigned height, unsigned row_bytes,
                                   int bgra );

/* opengl.c */
struct opengl_funcs;
struct opengl_driver_funcs;
extern UINT PS4DRV_OpenGLInit( UINT version, const struct opengl_funcs *opengl_funcs,
                               const struct opengl_driver_funcs **driver_funcs );

/* ps4drv_main.c: the desktop's socket */
extern BOOL ps4drv_send( const struct ps4_display_header *header, const void *data, UINT data_size );
extern BOOL ps4drv_send_rows( const struct ps4_display_header *header, const void *bits, UINT stride );
extern BOOL ps4drv_send_frame( const struct ps4_display_header *header, const void *bits, UINT row_bytes );
extern BOOL ps4drv_display_ready(void);
extern BOOL ps4drv_send_frame_packed( const struct ps4_display_header *header, const void *bits );

#endif /* __WINE_PS4DRV_H */
