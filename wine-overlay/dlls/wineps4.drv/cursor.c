/*
 * wineps4.drv: programs' mouse cursors (WinePS4)
 *
 * The desktop draws the pointer. Over a program's windows it draws the cursor the program set:
 * none when a game hides it, its own shape when the program sets one of Windows' cursors (the
 * desktop's are drawn at the size the player chose), else the program's picture, sent once per
 * cursor. Where the cursor is and its clipping are the wineserver's (port/include/ps4_display.h):
 * the desktop reads them itself.
 *
 * The bitmap helpers are wineandroid.drv's.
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
#define OEMRESOURCE
#include "ps4drv.h"
#include "wine/debug.h"
#include "wine/unixlib.h"

WINE_DEFAULT_DEBUG_CHANNEL(ps4drv);

static pthread_mutex_t cursor_mutex = PTHREAD_MUTEX_INITIALIZER;
static HCURSOR sent[64];  /* cursors whose picture the desktop has */
static UINT sent_next;

static BOOL get_icon_info( HICON handle, ICONINFOEXW *ret )
{
    UNICODE_STRING module, res_name;
    ICONINFO info;

    module.Buffer = ret->szModName;
    module.MaximumLength = sizeof(ret->szModName) - sizeof(WCHAR);
    res_name.Buffer = ret->szResName;
    res_name.MaximumLength = sizeof(ret->szResName) - sizeof(WCHAR);
    if (!NtUserGetIconInfo( handle, &info, &module, &res_name, NULL, 0 )) return FALSE;
    ret->fIcon    = info.fIcon;
    ret->xHotspot = info.xHotspot;
    ret->yHotspot = info.yHotspot;
    ret->hbmColor = info.hbmColor;
    ret->hbmMask  = info.hbmMask;
    ret->wResID   = res_name.Length ? 0 : LOWORD(res_name.Buffer);
    ret->szModName[module.Length] = 0;
    ret->szResName[res_name.Length] = 0;
    return TRUE;
}

/* Windows' own cursors (user32's, and comctl32's copies of them): their OCR_* number */
struct system_cursor
{
    WORD id;   /* the resource */
    UINT ocr;  /* the shape */
};

static UINT get_cursor_system_id( const ICONINFOEXW *info )
{
    static const struct system_cursor user32[] =
    {
        { OCR_NORMAL, OCR_NORMAL }, { OCR_IBEAM, OCR_IBEAM }, { OCR_WAIT, OCR_WAIT }, { OCR_CROSS, OCR_CROSS },
        { OCR_UP, OCR_UP }, { OCR_SIZE, OCR_SIZEALL }, { OCR_SIZEALL, OCR_SIZEALL }, { OCR_SIZENWSE, OCR_SIZENWSE },
        { OCR_SIZENESW, OCR_SIZENESW }, { OCR_SIZEWE, OCR_SIZEWE }, { OCR_SIZENS, OCR_SIZENS },
        { OCR_NO, OCR_NO }, { OCR_HAND, OCR_HAND }, { OCR_APPSTARTING, OCR_APPSTARTING }, { OCR_HELP, OCR_HELP },
        { 0 }
    };
    static const struct system_cursor comctl32[] =
    {
        { 105, OCR_NORMAL }, { 106, OCR_SIZEWE }, { 107, OCR_SIZEWE }, { 135, OCR_SIZENS }, { 0 }
    };
    const struct system_cursor *table;
    const WCHAR *module;
    UINT i;

    if (info->szResName[0]) return 0;  /* (named resources: the program's own) */
    if ((module = wcsrchr( info->szModName, '\\' ))) module++;
    else module = info->szModName;
    if (!wcsicmp( module, L"user32.dll" )) table = user32;
    else if (!wcsicmp( module, L"comctl32.dll" )) table = comctl32;
    else return 0;
    for (i = 0; table[i].id; i++) if (table[i].id == info->wResID) return table[i].ocr;
    return 0;
}

/* a monochrome cursor's AND and XOR masks as ARGB (wineandroid.drv's) */
static unsigned int *get_mono_icon_argb( HDC hdc, HBITMAP bmp, unsigned int *width, unsigned int *height )
{
    BITMAP bm;
    char *mask;
    unsigned int i, j, stride, mask_size, bits_size, *bits = NULL, *ptr;

    if (!NtGdiExtGetObjectW( bmp, sizeof(bm), &bm )) return NULL;
    stride = ((bm.bmWidth + 15) >> 3) & ~1;
    mask_size = stride * bm.bmHeight;
    if (!(mask = malloc( mask_size ))) return NULL;
    if (!NtGdiGetBitmapBits( bmp, mask_size, mask )) goto done;

    bm.bmHeight /= 2;
    bits_size = bm.bmWidth * bm.bmHeight * sizeof(*bits);
    if (!(bits = malloc( bits_size ))) goto done;

    ptr = bits;
    for (i = 0; i < bm.bmHeight; i++)
        for (j = 0; j < bm.bmWidth; j++, ptr++)
        {
            int and = ((mask[i * stride + j / 8] << (j % 8)) & 0x80);
            int xor = ((mask[(i + bm.bmHeight) * stride + j / 8] << (j % 8)) & 0x80);
            if (!xor && and)
                *ptr = 0;
            else if (xor && !and)
                *ptr = 0xffffffff;
            else
                *ptr = 0xff000000;  /* ("invert" pixels drawn black) */
        }

    *width = bm.bmWidth;
    *height = bm.bmHeight;

done:
    free( mask );
    return bits;
}

/* a cursor's picture as ARGB, its alpha from the mask when the colours have none (wineandroid.drv's) */
static unsigned int *get_bitmap_argb( HDC hdc, HBITMAP color, HBITMAP mask, unsigned int *width,
                                      unsigned int *height )
{
    char buffer[FIELD_OFFSET( BITMAPINFO, bmiColors[256] )];
    BITMAPINFO *info = (BITMAPINFO *)buffer;
    BITMAP bm;
    unsigned int *ptr, *bits = NULL;
    unsigned char *mask_bits = NULL;
    int i, j;
    BOOL has_alpha = FALSE;

    if (!color) return get_mono_icon_argb( hdc, mask, width, height );

    if (!NtGdiExtGetObjectW( color, sizeof(bm), &bm )) return NULL;
    memset( info, 0, sizeof(BITMAPINFOHEADER) );
    info->bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info->bmiHeader.biWidth = bm.bmWidth;
    info->bmiHeader.biHeight = -bm.bmHeight;
    info->bmiHeader.biPlanes = 1;
    info->bmiHeader.biBitCount = 32;
    info->bmiHeader.biCompression = BI_RGB;
    info->bmiHeader.biSizeImage = bm.bmWidth * bm.bmHeight * 4;
    if (!(bits = malloc( bm.bmWidth * bm.bmHeight * sizeof(unsigned int) ))) goto failed;
    if (!NtGdiGetDIBitsInternal( hdc, color, 0, bm.bmHeight, bits, info, DIB_RGB_COLORS, 0, 0 )) goto failed;

    *width = bm.bmWidth;
    *height = bm.bmHeight;

    for (i = 0; i < bm.bmWidth * bm.bmHeight; i++)
        if ((has_alpha = (bits[i] & 0xff000000) != 0)) break;

    if (!has_alpha)
    {
        unsigned int width_bytes = (bm.bmWidth + 31) / 32 * 4;
        info->bmiHeader.biBitCount = 1;
        info->bmiHeader.biSizeImage = width_bytes * bm.bmHeight;
        if (!(mask_bits = malloc( info->bmiHeader.biSizeImage ))) goto failed;
        if (!NtGdiGetDIBitsInternal( hdc, mask, 0, bm.bmHeight, mask_bits, info, DIB_RGB_COLORS, 0, 0 )) goto failed;
        ptr = bits;
        for (i = 0; i < bm.bmHeight; i++)
            for (j = 0; j < bm.bmWidth; j++, ptr++)
                if (!((mask_bits[i * width_bytes + j / 8] << (j % 8)) & 0x80)) *ptr |= 0xff000000;
        free( mask_bits );
    }
    return bits;

failed:
    free( bits );
    free( mask_bits );
    *width = *height = 0;
    return NULL;
}

/* (cursor_mutex) whether the desktop has this one's picture; else it will */
static BOOL already_sent( HCURSOR handle )
{
    UINT i;

    for (i = 0; i < ARRAY_SIZE(sent); i++) if (sent[i] == handle) return TRUE;
    sent[sent_next++ % ARRAY_SIZE(sent)] = handle;
    return FALSE;
}

void PS4DRV_SetCursor( HWND hwnd, HCURSOR handle )
{
    struct ps4_display_header msg = { .type = PS4_DISPLAY_CURSOR, .hwnd = (UINT_PTR)handle };
    unsigned int width = 0, height = 0, *bits = NULL;
    ICONINFOEXW info;
    UINT id;

    if (!handle)
    {
        msg.flags = PS4_CURSOR_HIDDEN;
        ps4drv_send( &msg, NULL, 0 );
        return;
    }
    if (!get_icon_info( handle, &info )) return;
    if ((id = get_cursor_system_id( &info )))
    {
        msg.flags = PS4_CURSOR_SYSTEM;
        msg.right = id;
        ps4drv_send( &msg, NULL, 0 );
    }
    else
    {
        BOOL known;

        pthread_mutex_lock( &cursor_mutex );
        known = already_sent( handle );
        pthread_mutex_unlock( &cursor_mutex );
        if (!known)
        {
            HDC hdc = NtGdiCreateCompatibleDC( 0 );
            bits = get_bitmap_argb( hdc, info.hbmColor, info.hbmMask, &width, &height );
            NtGdiDeleteObjectApp( hdc );
        }
        if (info.xHotspot >= width && bits) info.xHotspot = width / 2;
        if (info.yHotspot >= height && bits) info.yHotspot = height / 2;
        msg.flags = PS4_CURSOR_IMAGE;
        msg.left = info.xHotspot;
        msg.top = info.yHotspot;
        msg.width = bits ? width : 0;   /* (0: the picture it has) */
        msg.height = bits ? height : 0;
        ps4drv_send( &msg, bits, bits ? width * height * 4 : 0 );
        free( bits );
    }
    NtGdiDeleteObjectApp( info.hbmColor );
    NtGdiDeleteObjectApp( info.hbmMask );
}

void PS4DRV_DestroyCursorIcon( HCURSOR handle )
{
    UINT i;

    pthread_mutex_lock( &cursor_mutex );
    for (i = 0; i < ARRAY_SIZE(sent); i++) if (sent[i] == handle) sent[i] = 0;
    pthread_mutex_unlock( &cursor_mutex );
}
