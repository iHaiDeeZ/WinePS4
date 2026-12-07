/* WinePS4: the Unix libraries linked into the app, for ps4_dlopen/ps4_dlsym (ps4_wine_port.c).
 *
 * win32u.so, wineps4.so and the MODULE ones are Unix halves of builtin DLLs: ntdll looks up their
 * __wine_unix_call_funcs (renamed when linked, see app/CMakeLists.txt). libfreetype.so.6 is what
 * win32u's freetype.c loads the FreeType functions from. */
#include <stddef.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_GLYPH_H
#include FT_LCD_FILTER_H
#include FT_MODULE_H
#include FT_OUTLINE_H
#include FT_SYNTHESIS_H
#include FT_TRIGONOMETRY_H
#include FT_TRUETYPE_TABLES_H
#include FT_SFNT_NAMES_H
#include FT_SIZES_H
#include FT_WINFONTS_H

struct ps4_symbol { const char *name; void *addr; };
struct ps4_unixlib { const char *name; const struct ps4_symbol *symbols; };

extern const void *win32u_unix_call_funcs[];  /* (no 32-bit table: WoW64 uses the 64-bit win32u) */
extern const void *wineps4drv_unix_call_funcs[], *wineps4drv_unix_call_wow64_funcs[];

static const struct ps4_symbol win32u_symbols[] =
{
    { "__wine_unix_call_funcs", win32u_unix_call_funcs },
    { NULL, NULL }
};

static const struct ps4_symbol wineps4drv_symbols[] =
{
    { "__wine_unix_call_funcs", wineps4drv_unix_call_funcs },
    { "__wine_unix_call_wow64_funcs", wineps4drv_unix_call_wow64_funcs },
    { NULL, NULL }
};

/* the other modules' Unix halves (app/CMakeLists.txt, wine_module_unixlib); MODULE_WOW64 for the
 * ones with a 32-bit table too (an unresolved weak reference would be an import create-fself
 * can't place) */
#define MODULE(m) \
    extern const void *m##_unix_call_funcs[]; \
    static const struct ps4_symbol m##_symbols[] = \
    { \
        { "__wine_unix_call_funcs", m##_unix_call_funcs }, \
        { NULL, NULL } \
    };
#define MODULE_WOW64(m) \
    extern const void *m##_unix_call_funcs[], *m##_unix_call_wow64_funcs[]; \
    static const struct ps4_symbol m##_symbols[] = \
    { \
        { "__wine_unix_call_funcs", m##_unix_call_funcs }, \
        { "__wine_unix_call_wow64_funcs", m##_unix_call_wow64_funcs }, \
        { NULL, NULL } \
    };
MODULE_WOW64(ws2_32)
MODULE(nsiproxy)
MODULE_WOW64(dnsapi)
MODULE_WOW64(bcrypt)
MODULE(mountmgr)
MODULE_WOW64(crypt32)
MODULE_WOW64(secur32)
MODULE_WOW64(opengl32)
MODULE_WOW64(dwrite)
#ifndef WINEPS4_LITE
MODULE_WOW64(winevulkan)
/* (games' videos: Media Foundation and DirectShow decode through winegstreamer, whose Unix half is
 * FFmpeg here, dlls/winegstreamer/unix_ffmpeg.c; not in the lite image, which has no video decoders) */
MODULE_WOW64(winegstreamer)
#endif
MODULE(winebus)

#ifndef WINEPS4_LITE  /* (wineps4-lite.bin, the app's image without the GPU's driver: no Vulkan at all) */
/* libvulkan.so.1, what win32u's vulkan.c loads Vulkan from: the PS4's GPU (RADV, linked into the app)
 * with ps4-kit's window system (gpu/ps4_vk_wsi.cpp: a headless surface, and swapchains whose frames
 * go to the display driver, wineps4.drv's vulkan.c) */
typedef void (*ps4_vk_function)(void);
extern void *ps4kit_vk_get_instance_proc_addr( void );

static ps4_vk_function ps4_vkGetInstanceProcAddr( void *instance, const char *name )
{
    ps4_vk_function (*get_instance_proc_addr)( void *, const char * ) = ps4kit_vk_get_instance_proc_addr();
    return get_instance_proc_addr( instance, name );
}

static ps4_vk_function ps4_vkGetDeviceProcAddr( void *device, const char *name )
{
    static ps4_vk_function (*get_device_proc_addr)( void *, const char * );

    /* (the kit's own, which keeps its swapchain and submits: given for any instance) */
    if (!get_device_proc_addr)
        get_device_proc_addr = (ps4_vk_function (*)( void *, const char * ))ps4_vkGetInstanceProcAddr( NULL, "vkGetDeviceProcAddr" );
    return get_device_proc_addr( device, name );
}

static const struct ps4_symbol vulkan_symbols[] =
{
    { "vkGetInstanceProcAddr", (void *)ps4_vkGetInstanceProcAddr },
    { "vkGetDeviceProcAddr", (void *)ps4_vkGetDeviceProcAddr },
    { NULL, NULL }
};

/* libEGL.so.1, what win32u's opengl.c loads OpenGL from (v00.74): Mesa's EGL on Zink, linked into the app. win32u
 * looks up these two and everything else, the GL functions too, through eglGetProcAddress
 * (EGL_KHR_client_get_all_proc_addresses) */
extern void *eglGetProcAddress( const char *name );
extern const char *eglQueryString( void *display, int name );

static const struct ps4_symbol egl_symbols[] =
{
    { "eglGetProcAddress", (void *)eglGetProcAddress },
    { "eglQueryString", (void *)eglQueryString },
    { NULL, NULL }
};
#endif

#define FT(f) { #f, (void *)f }
static const struct ps4_symbol freetype_symbols[] =
{
    FT(FT_Done_Face), FT(FT_Get_Char_Index), FT(FT_Get_First_Char), FT(FT_Get_Next_Char),
    FT(FT_Get_Sfnt_Name), FT(FT_Get_Sfnt_Name_Count), FT(FT_Get_Sfnt_Table),
    FT(FT_Get_TrueType_Engine_Type), FT(FT_Get_WinFNT_Header), FT(FT_Init_FreeType),
    FT(FT_Library_SetLcdFilter), FT(FT_Library_Version), FT(FT_Load_Glyph), FT(FT_Load_Sfnt_Table),
    FT(FT_Matrix_Multiply), FT(FT_MulDiv), FT(FT_MulFix), FT(FT_New_Face), FT(FT_New_Memory_Face),
    FT(FT_Outline_Embolden), FT(FT_Outline_Get_Bitmap), FT(FT_Outline_Get_CBox),
    FT(FT_Outline_Transform), FT(FT_Outline_Translate), FT(FT_Property_Set), FT(FT_Render_Glyph),
    FT(FT_Set_Charmap), FT(FT_Set_Pixel_Sizes), FT(FT_Vector_Length), FT(FT_Vector_Transform),
    FT(FT_Vector_Unit), FT(FT_Done_FreeType), FT(FT_Get_Kerning), FT(FT_Outline_Get_Orientation),
    FT(FT_Get_Glyph_Name), FT(FT_GlyphSlot_Embolden), FT(FT_Select_Charmap),
    /* dwrite's */
    FT(FT_Activate_Size), FT(FT_Done_Glyph), FT(FT_Done_Size), FT(FT_Get_Glyph), FT(FT_Glyph_Copy),
    FT(FT_Glyph_Get_CBox), FT(FT_Glyph_Transform), FT(FT_New_Size), FT(FT_Outline_Copy),
    FT(FT_Outline_Decompose), FT(FT_Outline_Done), FT(FT_Outline_EmboldenXY), FT(FT_Outline_New),
    { NULL, NULL }
};

const struct ps4_unixlib ps4_unixlibs[] =
{
    { "win32u.so", win32u_symbols },
    { "wineps4.so", wineps4drv_symbols },
    { "ws2_32.so", ws2_32_symbols },
    { "nsiproxy.so", nsiproxy_symbols },
    { "dnsapi.so", dnsapi_symbols },
    { "bcrypt.so", bcrypt_symbols },
    { "mountmgr.so", mountmgr_symbols },
    { "crypt32.so", crypt32_symbols },
    { "secur32.so", secur32_symbols },
    { "opengl32.so", opengl32_symbols },
    { "dwrite.so", dwrite_symbols },
#ifndef WINEPS4_LITE
    { "winevulkan.so", winevulkan_symbols },
    { "winegstreamer.so", winegstreamer_symbols },
#endif
    { "winebus.so", winebus_symbols },
    { "libfreetype.so.6", freetype_symbols },
#ifndef WINEPS4_LITE
    { "libvulkan.so.1", vulkan_symbols },
    { "libEGL.so.1", egl_symbols },
#endif
    { NULL, NULL }
};
