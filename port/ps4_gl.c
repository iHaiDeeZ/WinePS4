/* WinePS4: what Mesa's OpenGL (EGL on Zink, app/CMakeLists.txt's MESA_GL) asks of the app, in wineps4.bin only
 * (wineps4-lite.bin has no Mesa). As OrbisWeb's GPU web process gives it (Wisp app/src/child/child_main.cpp). */
#include <stddef.h>

/* Zink's Vulkan: the kit's RADV, linked into the app (the OpenCE Halo port's Zink loader asks the app for it) */
void *ps4kit_vk_get_instance_proc_addr( void );
void *zink_ps4_vk_get_instance_proc_addr( void ) { return ps4kit_vk_get_instance_proc_addr(); }

/* Gallium's DRI target refers to the KMS render-only driver, which needs a DRM device; the PS4 has none */
struct pipe_screen;
struct pipe_screen *kmsro_drm_screen_create( int fd, const void *config ) { return NULL; }

/* Mesa's C++ reads its thread-local GL context (a C __thread variable, nothing to initialize) through a weakly
 * referenced TLS init function: undefined, it would be an import create-fself can't place */
void _ZTH23_mesa_glapi_tls_Context( void ) { }
