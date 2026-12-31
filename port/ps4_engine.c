/* Game engines (v01.57, ps4_engine.h): Unreal Engine 4 and 5, Unity 5 and later. The desktop asks for a game's settings
 * page and as it starts one, a program's process as it begins (port/ps4_main.c program_engine), and ntdll as a Windows
 * program (Steam, a launcher) starts one: each finds it out again from the files, a few small reads, so nothing has to
 * be kept or passed on.
 *
 * What the engines get, each only where the game's own settings and command line say nothing:
 *   Unreal Engine 4, 5   -d3d11: Direct3D 12 on the PS4's GPU isn't there for it, and many games ask for it first
 *                        WINEPS4_THREAD_STACK_KB=2048: its programs give a thread that asks for no size 12 MB of stack,
 *                        and stacks are backed whole here (Granny Remake: 24 such threads, 230 MiB less)
 *   Unreal Engine 5      -corelimit=5: worker threads for 5 cores, the others for its own render threads and DXVK's
 *   Unity                -force-d3d11, for a game that has Direct3D 11 and tries Direct3D 12 or Vulkan first
 * The stacks were measured with Granny Remake (5.6). -corelimit=5 was only ever used together with other options, its own
 * gain isn't known; Unity's is from Unity's manual. Left out on purpose: DXVK's memory limits (the driver's own are the
 * same 2048 and 1024 MiB) and reading ahead (it takes 256 MiB; the game's page has it).
 *
 * (v01.61) Unreal Engine's games get graphics settings for the PS4 too (graphics_text), so that nobody has to copy an
 * Engine.ini: the engine reads them from the user's UserEngine.ini, which is written anew as a game starts, with or
 * without them as that game's switch has it. They change how a game looks: WINEPS4_ENGINE_GRAPHICS=0 leaves them out. */
#include "ps4_engine.h"

#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef PS4_ENGINE_DATA_DIR
#define PS4_ENGINE_DATA_DIR "/data/WinePS4"  /* (the tests' own) */
#endif
#define PREFIX PS4_ENGINE_DATA_DIR "/prefix"

/* --- files ------------------------------------------------------------------------------------------------------ */

static int is_dir( const char *path )
{
    struct stat st;
    return !stat( path, &st ) && S_ISDIR( st.st_mode );
}

static long long file_size( const char *path )  /* -1: no file */
{
    struct stat st;
    return !stat( path, &st ) && S_ISREG( st.st_mode ) ? (long long)st.st_size : -1;
}

static int ends_with( const char *s, const char *end )
{
    const size_t n = strlen( s ), len = strlen( end );
    return n >= len && !strcasecmp( s + n - len, end );
}

static int contains( const char *s, const char *part )  /* (case aside) */
{
    const size_t len = strlen( part );
    for (; *s; s++) if (!strncasecmp( s, part, len )) return 1;
    return 0;
}

/* dir/name, or the entry whose name differs only in case (Windows' names ignore it, the console's disk doesn't):
 * whether it is there */
static int entry_in( const char *dir, const char *name, char *out, size_t size )
{
    struct stat st;
    struct dirent *e;
    DIR *d;
    int found = 0;

    if (snprintf( out, size, "%s/%s", dir, name ) >= (int)size) return 0;
    if (!stat( out, &st )) return 1;
    if (!(d = opendir( dir ))) return 0;
    while (!found && (e = readdir( d )))
        if (!strcasecmp( e->d_name, name )) found = snprintf( out, size, "%s/%s", dir, e->d_name ) < (int)size;
    closedir( d );
    return found;
}

/* the same for a relative path with '/' or '\' between its names */
static int path_in( const char *dir, const char *relative, char *out, size_t size )
{
    char name[256], next[1024];
    size_t n;

    if (snprintf( out, size, "%s", dir ) >= (int)size) return 0;
    while (*relative)
    {
        n = strcspn( relative, "/\\" );
        if (n >= sizeof(name)) return 0;
        if (n)
        {
            memcpy( name, relative, n );
            name[n] = 0;
            if (!strcmp( name, ".." ) || !entry_in( out, name, next, sizeof(next) )) return 0;
            if (snprintf( out, size, "%s", next ) >= (int)size) return 0;
        }
        relative += n + (relative[n] != 0);
    }
    return 1;
}

/* A program's path as the console's: a Unix one, or a Windows one on C: or Z: (another drive's: its link in the
 * prefix). Windows' own folder has no games. */
static int console_path( const char *path, char *out, size_t size )
{
    char drive[] = "x:", root[256];

    if (path[0] == '/')
    {
        if (snprintf( out, size, "%s", path ) >= (int)size) return 0;
        if (!strncmp( path, PREFIX "/drive_c/windows/", strlen( PREFIX "/drive_c/windows/" ) ) ||
            !strncmp( path, PREFIX "/dosdevices/c:/windows/", strlen( PREFIX "/dosdevices/c:/windows/" ) )) return 0;
        return file_size( out ) >= 0 || path_in( "", path + 1, out, size );
    }
    if (!isalpha( (unsigned char)path[0] ) || path[1] != ':' || (path[2] != '\\' && path[2] != '/')) return 0;
    if (!strncasecmp( path, "c:\\windows\\", 11 )) return 0;
    drive[0] = (char)tolower( (unsigned char)path[0] );
    if (drive[0] == 'z') return path_in( "", path + 3, out, size );
    if (drive[0] == 'c') return path_in( PREFIX "/drive_c", path + 3, out, size );
    snprintf( root, sizeof(root), PREFIX "/dosdevices/%s", drive );
    return path_in( root, path + 3, out, size );
}

static void parent_of( char *path )  /* "" for the root's */
{
    char *slash = strrchr( path, '/' );
    if (slash) *slash = 0;
    else path[0] = 0;
}

static const char *base_of( const char *path )
{
    const char *slash = strrchr( path, '/' );
    return slash ? slash + 1 : path;
}

static int read_at( int fd, long long at, void *buffer, size_t size )
{
    return at >= 0 && pread( fd, buffer, size, (off_t)at ) == (ssize_t)size;
}

static uint32_t le16( const uint8_t *p ) { return p[0] | p[1] << 8; }
static uint32_t le32( const uint8_t *p ) { return le16( p ) | le16( p + 2 ) << 16; }
static uint32_t be32( const uint8_t *p ) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

/* --- a Windows program's header and resources ------------------------------------------------------------------- */

struct pe
{
    int fd;
    unsigned int sections;
    struct { uint32_t va, size, at; } section[32];
    unsigned int machine;         /* 0x14c: 32 bits, 0x8664: 64 */
    uint32_t rsrc;                /* the resources' address, 0 none */
    unsigned long long stack;     /* SizeOfStackReserve */
};

static long long pe_offset( const struct pe *pe, uint32_t va )
{
    unsigned int i;
    for (i = 0; i < pe->sections; i++)
        if (va >= pe->section[i].va && va - pe->section[i].va < pe->section[i].size)
            return (long long)pe->section[i].at + (va - pe->section[i].va);
    return -1;
}

static int pe_open( const char *path, struct pe *pe )
{
    uint8_t head[24], optional[240], section[40];
    uint32_t at, size, dirs;
    unsigned int i, count;

    memset( pe, 0, sizeof(*pe) );
    if (file_size( path ) < 0x200) { pe->fd = -1; return 0; }
    if ((pe->fd = open( path, O_RDONLY | O_CLOEXEC )) < 0) return 0;
    if (!read_at( pe->fd, 0, optional, 64 ) || optional[0] != 'M' || optional[1] != 'Z') goto bad;
    at = le32( optional + 0x3c );
    if (!read_at( pe->fd, at, head, sizeof(head) ) || memcmp( head, "PE\0\0", 4 )) goto bad;
    pe->machine = le16( head + 4 );
    count = le16( head + 6 );
    size = le16( head + 20 );
    memset( optional, 0, sizeof(optional) );
    if (size < 128 || !read_at( pe->fd, at + 24, optional, size < sizeof(optional) ? size : sizeof(optional) )) goto bad;
    if (le16( optional ) == 0x20b) pe->stack = le32( optional + 72 ) | (unsigned long long)le32( optional + 76 ) << 32, dirs = 112;
    else if (le16( optional ) == 0x10b) pe->stack = le32( optional + 72 ), dirs = 96;
    else goto bad;
    if (size >= dirs + 24) pe->rsrc = le32( optional + dirs + 16 );  /* (the third directory) */
    for (i = 0; i < count && i < sizeof(pe->section) / sizeof(pe->section[0]); i++)
    {
        if (!read_at( pe->fd, at + 24 + size + i * 40, section, sizeof(section) )) break;
        pe->section[i].va = le32( section + 12 );
        pe->section[i].size = le32( section + 16 );  /* (what the file has of it) */
        pe->section[i].at = le32( section + 20 );
        pe->sections++;
    }
    return 1;
bad:
    close( pe->fd );
    pe->fd = -1;
    return 0;
}

static void pe_close( struct pe *pe )
{
    if (pe->fd >= 0) close( pe->fd );
    pe->fd = -1;
}

/* the entry with this id (0: the first) in the resource directory at `dir` from the resources' start: its offset */
static uint32_t rsrc_entry( const struct pe *pe, long long base, uint32_t dir, uint32_t id )
{
    uint8_t head[16], entry[8];
    unsigned int i, named, count;

    if (dir > 0x1000000 || !read_at( pe->fd, base + dir, head, sizeof(head) )) return 0;
    named = le16( head + 12 );
    count = named + le16( head + 14 );
    for (i = id ? named : 0; i < count && i < 512; i++)
    {
        if (!read_at( pe->fd, base + dir + 16 + i * 8, entry, sizeof(entry) )) return 0;
        if (!id || le32( entry ) == id) return le32( entry + 4 );
    }
    return 0;
}

/* a resource's data (its first language), at most `size` bytes of it: how many, 0 none */
static size_t pe_resource( const struct pe *pe, uint32_t type, uint32_t id, uint8_t *out, size_t size )
{
    const long long base = pe->rsrc ? pe_offset( pe, pe->rsrc ) : -1;
    uint8_t data[8];
    uint32_t at;

    if (base < 0) return 0;
    if (!((at = rsrc_entry( pe, base, 0, type )) & 0x80000000)) return 0;
    if (!((at = rsrc_entry( pe, base, at & 0x7fffffff, id )) & 0x80000000)) return 0;
    if (!(at = rsrc_entry( pe, base, at & 0x7fffffff, 0 )) || (at & 0x80000000)) return 0;
    if (!read_at( pe->fd, base + at, data, sizeof(data) )) return 0;
    if (le32( data + 4 ) < size) size = le32( data + 4 );
    return size && read_at( pe->fd, pe_offset( pe, le32( data ) ), out, size ) ? size : 0;
}

/* The version resource: its four numbers, and a text in it that follows `mark` ("+Release-"), up to a '-' */
static int pe_version( const struct pe *pe, unsigned int number[4], const char *mark, char *after, size_t size )
{
    const size_t max = 8192, len = strlen( mark );
    uint8_t *data = malloc( max );
    size_t n, i, j;
    int found = 0;

    if (after) after[0] = 0;
    if (!data) return 0;
    n = pe_resource( pe, 16 /* RT_VERSION */, 0, data, max );
    for (i = 0; i + 24 <= n && i < 128; i += 4)
        if (le32( data + i ) == 0xfeef04bd)
        {
            number[0] = le16( data + i + 10 ), number[1] = le16( data + i + 8 );
            number[2] = le16( data + i + 14 ), number[3] = le16( data + i + 12 );
            found = 1;
            break;
        }
    for (i = 0; found && after && i + 2 * len <= n; i += 2)
    {
        for (j = 0; j < len && le16( data + i + 2 * j ) == (uint8_t)mark[j]; j++) {}
        if (j < len) continue;
        for (i += 2 * len, j = 0; i + 2 <= n && j + 1 < size; i += 2, j++)
        {
            const uint32_t ch = le16( data + i );
            if (ch != '.' && (ch < '0' || ch > '9')) break;
            after[j] = (char)ch;
        }
        after[j] = 0;
        break;
    }
    free( data );
    return found;
}

/* --- the DLLs a game brings (v01.65) ---------------------------------------------------------------------------- */

/* whether its version resource names Microsoft */
static int is_microsofts( const struct pe *pe )
{
    static const char mark[] = "Microsoft Corp";
    const size_t max = 8192;
    uint8_t *data = malloc( max );
    size_t n, i, j;
    int found = 0;

    if (!data) return 1;
    n = pe_resource( pe, 16 /* RT_VERSION */, 0, data, max );
    for (i = 0; !found && i + 2 * (sizeof(mark) - 1) <= n; i += 2)
    {
        for (j = 0; mark[j] && le16( data + i + 2 * j ) == (uint8_t)mark[j]; j++) {}
        found = !mark[j];
    }
    free( data );
    return found;
}

int ps4_game_dlls( const char *path, char *out, size_t size )
{
    static const char *const names[] =
    {
        /* what mods and fan patches are loaded by (not xinput: Wine's own is the controller's way in) */
        "dinput8", "dinput", "winmm", "version", "winhttp", "dsound", "ddraw", "opengl32",
        /* the Visual C++ runtimes: Wine's end a program that calls what they do not have (Proton takes the game's too) */
        "atl100", "atl110", "atl120", "atl140", "msvcp100", "msvcp110", "msvcp120", "msvcp140", "msvcp140_1",
        "msvcp140_2", "msvcp140_atomic_wait", "msvcp140_codecvt_ids", "msvcr100", "msvcr110", "msvcr120", "vcruntime140",
        "vcruntime140_1", "concrt140", "vcomp100", "vcomp110", "vcomp120", "vcomp140",
    };
    const unsigned int mods = 8;
    char folder[1024], file[1300];
    unsigned int machine, i;
    size_t used = 0;
    struct dirent *e;
    struct pe pe;
    int count = 0;
    DIR *d;

    if (!size) return 0;
    out[0] = 0;
    if (!path || !ends_with( path, ".exe" ) || !console_path( path, folder, sizeof(folder) ) || !pe_open( folder, &pe )) return 0;
    machine = pe.machine;
    pe_close( &pe );
    parent_of( folder );
    if (!(d = opendir( folder ))) return 0;
    while ((e = readdir( d )))  /* (one look through the folder, not a search for each name) */
    {
        const size_t len = strlen( e->d_name );

        if (len < 5 || strcasecmp( e->d_name + len - 4, ".dll" )) continue;
        for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
            if (strlen( names[i] ) == len - 4 && !strncasecmp( e->d_name, names[i], len - 4 )) break;
        if (i == sizeof(names) / sizeof(names[0])) continue;
        if (snprintf( file, sizeof(file), "%s/%s", folder, e->d_name ) >= (int)sizeof(file) || !pe_open( file, &pe )) continue;
        if (pe.machine == machine && (i >= mods || !is_microsofts( &pe )) && used + strlen( names[i] ) + 6 < size)
        {
            used += (size_t)snprintf( out + used, size - used, "%s%s=n,b", used ? ";" : "", names[i] );
            count++;
        }
        pe_close( &pe );
    }
    closedir( d );
    return count;
}

/* --- Unreal Engine ---------------------------------------------------------------------------------------------- */

/* The version an Unreal Engine program carries: "++UE5+Release-5.6" in its version's texts, or its numbers when they
 * can be the engine's (the engine's by default; a studio puts its own there) */
static int unreal_version( const char *path, struct ps4_engine *engine, int sure )
{
    unsigned int n[4] = { 0 };
    char release[16];
    struct pe pe;
    int major = 0, minor = 0;

    if (!pe_open( path, &pe )) return 0;
    if (pe_version( &pe, n, "+Release-", release, sizeof(release) ))
    {
        if (sscanf( release, "%d.%d", &major, &minor ) != 2 || major < 4 || major > 9) major = 0;
        if (!major && sure && !n[3] && ((n[0] == 4 && n[1] <= 27) || (n[0] == 5 && n[1] <= 30))) major = n[0], minor = n[1];
    }
    pe_close( &pe );
    if (!major) return 0;
    engine->major = major, engine->minor = minor;
    if ((int)n[0] == major && (int)n[1] == minor) snprintf( engine->version, sizeof(engine->version), "%u.%u.%u", n[0], n[1], n[2] );
    else snprintf( engine->version, sizeof(engine->version), "%d.%d", major, minor );
    return 1;
}

/* 4 or 5 from the package's files: the prerequisites' installer, or the table of contents of its archives (.utoc, its
 * version after 16 bytes: 4 and later are Unreal Engine 5's); 0 not known */
static int unreal_generation( const char *root, const char *project )
{
    char path[1024], paks[1024];
    uint8_t head[17];
    struct dirent *e;
    int fd, major = 0;
    DIR *d;

    if (path_in( root, "Engine/Extras/Redist/en-us/UEPrereqSetup_x64.exe", path, sizeof(path) )) return 5;
    if (path_in( root, "Engine/Extras/Redist/en-us/UE4PrereqSetup_x64.exe", path, sizeof(path) )) return 4;
    if (!path_in( project, "Content/Paks", paks, sizeof(paks) ) || !(d = opendir( paks ))) return 0;
    while (!major && (e = readdir( d )))
    {
        if (!ends_with( e->d_name, ".utoc" ) || snprintf( path, sizeof(path), "%s/%s", paks, e->d_name ) >= (int)sizeof(path)) continue;
        if (file_size( path ) < 144 || (fd = open( path, O_RDONLY | O_CLOEXEC )) < 0) continue;
        if (read_at( fd, 0, head, sizeof(head) ) && !memcmp( head, "-==--==--==--==-", 16 )) major = head[16] >= 4 ? 5 : 4;
        close( fd );
    }
    closedir( d );
    return major;
}

/* <root>/<Project>/Binaries/Win64/<Project>-Win64-Shipping.exe (or a name of the studio's own), with
 * <root>/<Project>/Content and <root>/Engine. Unreal Engine 3 has its Binaries in the first folder: not this. */
static int unreal_program( const char *path, struct ps4_engine *engine )
{
    static const char *const helpers[] = { "CrashReportClient", "EpicWebHelper", "UnrealCEFSubProcess", "PrereqSetup" };
    char project[1024], root[1024], other[1024];
    const char *name = base_of( path );
    const int shipping = contains( name, "-Shipping" );
    unsigned int i;
    struct pe pe;

    for (i = 0; i < sizeof(helpers) / sizeof(helpers[0]); i++) if (contains( name, helpers[i] )) return 0;
    snprintf( project, sizeof(project), "%s", path );
    parent_of( project );  /* .../Win64 */
    parent_of( project );  /* .../Binaries */
    if (strcasecmp( base_of( project ), "Binaries" )) return 0;
    parent_of( project );
    snprintf( root, sizeof(root), "%s", project );
    parent_of( root );
    if (!root[0] || !entry_in( project, "Content", other, sizeof(other) ) || !is_dir( other )) return 0;
    /* (the engine's code is in the program: no Unreal game's is small, a launcher or an anti-cheat's starter there is) */
    if (!shipping && (!entry_in( root, "Engine", other, sizeof(other) ) || !is_dir( other ) || file_size( path ) < 24 << 20)) return 0;
    if (!pe_open( path, &pe )) return 0;
    engine->big_stacks = pe.stack > 2048 * 1024;
    pe_close( &pe );
    engine->kind = PS4_ENGINE_UNREAL;
    if (engine->program != path) snprintf( engine->program, sizeof(engine->program), "%s", path );
    if (unreal_version( path, engine, shipping )) return 1;
    if (path_in( root, "Engine/Binaries/Win64/CrashReportClient.exe", other, sizeof(other) ) && unreal_version( other, engine, 1 )) return 1;
    if ((engine->major = unreal_generation( root, project ))) snprintf( engine->version, sizeof(engine->version), "%d", engine->major );
    return 1;
}

/* The program in the game's first folder, next to Engine: the engine's own launcher has the program it starts in a
 * resource (201: its path from there); another's is looked for in <Project>/Binaries/Win64 */
static int unreal_launcher( const char *path, struct ps4_engine *engine )
{
    char root[1024], other[1024], relative[512];
    uint8_t data[1024];
    size_t i, n = 0;
    struct dirent *e, *f;
    struct pe pe;
    DIR *d, *bin;

    snprintf( root, sizeof(root), "%s", path );
    parent_of( root );
    if (!root[0] || file_size( path ) > 32 << 20 || !entry_in( root, "Engine", other, sizeof(other) ) || !is_dir( other )) return 0;
    if (!pe_open( path, &pe )) return 0;
    n = pe_resource( &pe, 10 /* RT_RCDATA */, 201, data, sizeof(data) - 2 );
    pe_close( &pe );
    for (i = 0; i + 2 <= n && i / 2 < sizeof(relative) - 1 && le16( data + i ); i += 2)
        relative[i / 2] = le16( data + i ) < 0x80 ? (char)data[i] : '?';
    relative[i / 2] = 0;
    if (ends_with( relative, ".exe" ) && path_in( root, relative, other, sizeof(other) ) && unreal_program( other, engine ))
        return engine->launcher = 1;
    if (!(d = opendir( root ))) return 0;
    while (!engine->kind && (e = readdir( d )))
    {
        if (e->d_name[0] == '.' || !strcasecmp( e->d_name, "Engine" ) || strlen( e->d_name ) > 200) continue;
        snprintf( relative, sizeof(relative), "%s/Binaries/Win64", e->d_name );
        if (!path_in( root, relative, other, sizeof(other) ) || !(bin = opendir( other ))) continue;
        while (!engine->kind && (f = readdir( bin )))
        {
            char program[1024];
            if (contains( f->d_name, "-Shipping" ) && ends_with( f->d_name, ".exe" ) &&
                snprintf( program, sizeof(program), "%s/%s", other, f->d_name ) < (int)sizeof(program))
                unreal_program( program, engine );
        }
        closedir( bin );
    }
    closedir( d );
    if (engine->kind) engine->launcher = 2;  /* (or an uninstaller, a settings program: nothing says that it starts the game) */
    return engine->launcher;
}

/* --- Unity ------------------------------------------------------------------------------------------------------ */

static int unity_version_text( const char *text, struct ps4_engine *engine )
{
    int major, minor;
    if (sscanf( text, "%d.%d", &major, &minor ) != 2 || major < 3 || major > 9999) return 0;
    engine->major = major, engine->minor = minor;
    snprintf( engine->version, sizeof(engine->version), "%s", text );
    return 1;
}

/* The graphics the game was built for: the end of globalgamemanagers' BuildSettings object (class 141), after the
 * engine's version and a token: a list of numbers, the first one tried first (before 2018 or so two maps stand between
 * them). Taken only when what is read is a list of graphics Unity has. meta: the file's first bytes, its table of
 * objects among them. */
static void unity_apis( int fd, const uint8_t *meta, size_t n, uint32_t format, struct ps4_engine *engine )
{
    const size_t version_len = strlen( engine->version );
    unsigned int types, objects, i, build = ~0u, k;
    uint8_t object[8192];
    long long data, start = -1;
    size_t at, size = 0, p;

    if (format < 17 || format > 60) return;
    if (format >= 22 && be32( meta + 32 )) return;  /* (its objects 4 GB into it: a damaged file) */
    data = format >= 22 ? be32( meta + 36 ) : be32( meta + 12 );
    at = (format >= 22 ? 48 : 20) + version_len + 1 + 4;
    if (at + 5 > n || meta[at] /* (type trees: an editor's file) */ || meta[16] /* (big endian) */) return;
    types = le32( meta + at + 1 );
    for (at += 5, i = 0; i < types; i++)
    {
        if (at + 39 > n) return;
        if (le32( meta + at ) == 141) build = i;
        at += le32( meta + at ) == 114 ? 39 : 23;
    }
    if (build == ~0u || at + 4 > n) return;
    objects = le32( meta + at );
    for (at += 4, i = 0; i < objects && start < 0; i++)
    {
        const size_t entry = format >= 22 ? 24 : 20, offset = format >= 22 ? 8 : 4;
        at = (at + 3) & ~(size_t)3;
        if (at + entry > n) return;
        if (le32( meta + at + entry - 4 ) == build)
            start = data + le32( meta + at + 8 ), size = le32( meta + at + 8 + offset );
        at += entry;
    }
    if (start < 0 || size < 32) return;
    /* (the list of scenes comes first and can be long: the end has what is asked for) */
    if (size > sizeof(object)) start += (long long)(size - sizeof(object)), size = sizeof(object);
    if (!read_at( fd, start, object, size )) return;
    for (p = 4; p + version_len + 8 <= size; p++)
        if (le32( object + p - 4 ) == version_len && !memcmp( object + p, engine->version, version_len )) break;
    if (p + version_len + 8 > size) return;
    p += (version_len + 3) & ~(size_t)3;
    if (le32( object + p ) > size - p - 4) return;
    p += 4 + ((le32( object + p ) + 3) & ~3u);  /* the token */
    for (k = 0; k < 2; k++)
    {
        const uint32_t count = p + 4 <= size ? le32( object + p ) : 0;
        int known = count >= 1 && count <= 8 && p + 4 + count * 4 <= size;

        for (i = 0; known && i < count; i++)
        {
            const uint32_t api = le32( object + p + 4 + i * 4 );
            known = api == 1 || api == 2 || api == 4 || api == 8 || api == 11 || (api >= 16 && api <= 18) || api == 21;
        }
        if (known)
        {
            for (i = 0; i < count; i++) engine->apis[i] = (int)le32( object + p + 4 + i * 4 );
            engine->api_count = (int)count;
            return;
        }
        if (p + 4 > size || count > size / 20) return;
        p += 4 + count * 20;  /* the maps of older versions: a number and a hash, a hash and a hash */
        if (p + 4 > size || le32( object + p ) > size / 32) return;
        p += 4 + le32( object + p ) * 32;
    }
}

static int unity_program( const char *path, struct ps4_engine *engine )
{
    const size_t max = 65536;
    char dir[1024], data[1024], name[256], file[1024];
    uint8_t *head = NULL;
    size_t n = 0, len;
    struct pe pe;
    int fd = -1, player, stream;

    snprintf( dir, sizeof(dir), "%s", path );
    parent_of( dir );
    len = strlen( base_of( path ) ) - 4;  /* (without .exe) */
    if (len + 6 > sizeof(name)) return 0;
    snprintf( name, sizeof(name), "%.*s_Data", (int)len, base_of( path ) );
    if (!entry_in( dir, name, data, sizeof(data) ) || !is_dir( data )) return 0;
    player = entry_in( dir, "UnityPlayer.dll", file, sizeof(file) ) && file_size( file ) > 0;
    stream = 0;
    if (!entry_in( data, "globalgamemanagers", file, sizeof(file) ) && !entry_in( data, "mainData", file, sizeof(file) ))
        if (!(stream = entry_in( data, "data.unity3d", file, sizeof(file) )) && !player) return 0;
    engine->kind = PS4_ENGINE_UNITY;
    if (engine->program != path) snprintf( engine->program, sizeof(engine->program), "%s", path );
    if (file_size( file ) > 64 && (head = calloc( 1, max + 1 )) && (fd = open( file, O_RDONLY | O_CLOEXEC )) >= 0)
    {
        const ssize_t got = pread( fd, head, max, 0 );
        n = got > 0 ? (size_t)got : 0;
    }
    if (n > 64 && stream)
    {
        if (!memcmp( head, "UnityFS", 8 )) unity_version_text( (char *)head + 12 + strlen( (char *)head + 12 ) + 1, engine );
    }
    else if (n > 64)
    {
        const uint32_t format = be32( head + 8 );
        if (format >= 9 && format < 200 && unity_version_text( (char *)head + (format >= 22 ? 48 : 20), engine ))
            unity_apis( fd, head, n, format, engine );
    }
    if (fd >= 0) close( fd );
    free( head );
    if (!engine->major && player && entry_in( dir, "UnityPlayer.dll", file, sizeof(file) ) && pe_open( file, &pe ))
    {
        unsigned int v[4] = { 0 };
        char text[32];
        if (pe_version( &pe, v, "", NULL, 0 ))
        {
            snprintf( text, sizeof(text), "%u.%u.%u", v[0], v[1], v[2] );
            unity_version_text( text, engine );
        }
        pe_close( &pe );
    }
    engine->il2cpp = entry_in( dir, "GameAssembly.dll", file, sizeof(file) );
    return 1;
}

int ps4_engine_detect( const char *path, struct ps4_engine *engine )
{
    char program[1024];

    memset( engine, 0, sizeof(*engine) );
    if (!path || !ends_with( path, ".exe" ) || !console_path( path, program, sizeof(program) ) || file_size( program ) < 0)
        return PS4_ENGINE_NONE;
    if (!unreal_program( program, engine ) && !unity_program( program, engine )) unreal_launcher( program, engine );
    return engine->kind;
}

const char *ps4_engine_name( const struct ps4_engine *engine, char *out, size_t size )
{
    snprintf( out, size, "%s%s%s%s", engine->kind == PS4_ENGINE_UNREAL ? "Unreal Engine" : engine->kind == PS4_ENGINE_UNITY ? "Unity" : "",
              engine->version[0] ? " " : "", engine->version,
              engine->kind != PS4_ENGINE_UNITY ? "" : engine->il2cpp ? " (IL2CPP)" : " (Mono)" );
    return out;
}

/* --- the game's own settings, which go first -------------------------------------------------------------------- */

/* What the settings of one program say that matters here (-1: nothing) */
struct own_settings
{
    int on;        /* WINEPS4_ENGINE_DEFAULTS */
    int graphics;  /* WINEPS4_ENGINE_GRAPHICS */
    int vkd3d;     /* it has VKD3D-Proton */
    int cores;     /* it has a number of cores */
};

/* /data/WinePS4/profiles/<name>.ini: its [env] into own, its launch options added to args */
static void read_profile( const char *program, struct own_settings *own, char *args, size_t size )
{
    char path[512], line[1024], *p, *end;
    const char *name = strrchr( program, '\\' ), *off = getenv( "WINEPS4_PROFILES" );
    int section = 0;  /* 1 [env], 2 [args] */
    size_t i, n;
    FILE *f;

    if (off && !strcmp( off, "0" )) return;
    name = name ? name + 1 : base_of( program );
    n = (size_t)snprintf( path, sizeof(path), PS4_ENGINE_DATA_DIR "/profiles/" );
    for (i = 0; name[i] && n < sizeof(path) - 5; i++) path[n++] = (char)tolower( (unsigned char)name[i] );
    strcpy( path + n, ".ini" );
    if (!(f = fopen( path, "r" ))) return;
    while (fgets( line, sizeof(line), f ))
    {
        for (end = line + strlen( line ); end > line && isspace( (unsigned char)end[-1] ); ) *--end = 0;
        for (p = line; *p == ' ' || *p == '\t'; p++) {}
        if (!*p || *p == '#' || *p == ';') continue;
        if (*p == '[') section = !strncasecmp( p, "[env]", 5 ) ? 1 : !strncasecmp( p, "[args]", 6 ) ? 2 : 0;
        else if (section == 2)
        {
            n = strlen( args );
            snprintf( args + n, size - n, " %s", p );
        }
        else if (section == 1)
        {
            if (!strncmp( p, "WINEPS4_ENGINE_DEFAULTS=", 24 )) own->on = strcmp( p + 24, "0" ) != 0;
            if (!strncmp( p, "WINEPS4_ENGINE_GRAPHICS=", 24 )) own->graphics = strcmp( p + 24, "0" ) != 0;
            if (!strncmp( p, "WINEPS4_VKD3D_VERSION=", 22 )) own->vkd3d = p[22] != 0;
            if (!strncmp( p, "WINEPS4_CPU_COUNT=", 18 )) own->cores = p[18] != 0;
        }
    }
    fclose( f );
}

static int same_program( const char *path, const struct ps4_engine *engine )
{
    const char *name = strrchr( path, '\\' );
    return !strcasecmp( name ? name + 1 : base_of( path ), base_of( engine->program ) );
}

/* the program's settings (the game's first, then its launcher's over them), as the choices for every program (env.txt)
 * leave them; its launch options are added to args */
static struct own_settings settings_of( const char *path, const struct ps4_engine *engine, char *args, size_t size )
{
    const char *on = getenv( "WINEPS4_ENGINE_DEFAULTS" ), *graphics = getenv( "WINEPS4_ENGINE_GRAPHICS" );
    const char *vkd3d = getenv( "WINEPS4_VKD3D_VERSION" ), *cores = getenv( "WINEPS4_CPU_COUNT" );
    struct own_settings own = { !on || strcmp( on, "0" ), !graphics || strcmp( graphics, "0" ), vkd3d && *vkd3d, cores && *cores };

    read_profile( engine->program, &own, args, size );
    if (!same_program( path, engine )) read_profile( path, &own, args, size );
    return own;
}

int ps4_engine_on( const char *path, const struct ps4_engine *engine )
{
    char args[2] = "";
    return engine->kind && settings_of( path, engine, args, sizeof(args) ).on;
}

const char *ps4_engine_stack_kb( const struct ps4_engine *engine )
{
    return engine->kind == PS4_ENGINE_UNREAL && engine->big_stacks ? "2048" : NULL;
}

static int write_file( const char *path, const char *text, size_t size )
{
    char temp[600];
    ssize_t done = -1;
    int fd;

    snprintf( temp, sizeof(temp), "%s.new", path );
    if ((fd = open( temp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666 )) < 0) return 0;
    done = write( fd, text, size );
    if (!close( fd ) && done == (ssize_t)size && !rename( temp, path )) return 1;
    unlink( temp );
    return 0;
}

/* Whether the command line has the option (case aside), as a whole word, or as the start of one when it ends in '*' */
static int has_option( const char *line, const char *option )
{
    const size_t len = strcspn( option, "*" );
    const char *p;

    for (p = line; *p; p++)
        if ((p == line || p[-1] == ' ' || p[-1] == '"' || p[-1] == '\t') && !strncasecmp( p, option, len ) &&
            (option[len] || !p[len] || p[len] == ' ' || p[len] == '"' || p[len] == '\t')) return 1;
    return 0;
}

/* --- the user's UserEngine.ini ---
 * The engine reads settings for every game of a user from this file, after the game's own and before what the player's
 * copy of the game has saved (Saved/Config/Windows/Engine.ini, which so goes over it); no game has or writes it. */

/* Unreal Engine 5 stops when -d3d11 is asked of a game whose own settings list no Direct3D 11 shaders ("Unable to launch
 * with RHI 'D3D11' since the project is not configured to support it"), though they are in its files (Direct3D 12 draws
 * with the same ones). */
static const char d3d11_text[] =
    "[/Script/WindowsTargetPlatform.WindowsTargetSettings]\n"
    "+D3D11TargetedShaderFormats=PCD3D_SM5\n";

/* what v01.57 to v01.60 wrote: theirs to replace */
static const char old_text[] =
    "; Written by WinePS4 (Settings > Diagnostics > Settings for known game engines). Read by every Unreal Engine\n"
    "; game: lets those start on Direct3D 11 (-d3d11) whose own settings list only Direct3D 12. Yours to change.\n"
    "[/Script/WindowsTargetPlatform.WindowsTargetSettings]\n"
    "+D3D11TargetedShaderFormats=PCD3D_SM5\n";

/* Graphics settings for the PS4. [SystemSettings] goes over a game's own quality menu, so only what this GPU can't do at
 * a playable rate, or what stopped it, is here; the rest stays the game's and the player's:
 *   bloom         Unreal's convolution bloom (one of a game's looks for it) hung the PS4's GPU in Granny Remake's intro,
 *                 also at the lower qualities 1 and 2: 0 is the only one without it
 *   far shadows   one distance field pass over the whole screen for ambient occlusion
 *   shadow maps   1024 at most (2048 and 4096 on a PC's high)
 *   Lumen (5)     light and reflections traced through the scene: made for a PlayStation 5
 *   resolution (5) the scene at 67% of the picture's sides (1286x724 of 1920x1080, 45% of the pixels); menus stay sharp
 * Unreal Engine 4's games ran on the PS4 itself: they keep their resolution. */
static const char graphics_text[] =
    "\n"
    "[SystemSettings]\n"
    "r.BloomQuality=0\n"
    "r.DistanceFieldAO=0\n"
    "r.Shadow.MaxResolution=1024\n"
    "r.Shadow.MaxCSMResolution=1024\n"
    "r.Streaming.LimitPoolSizeToVRAM=1\n";
static const char graphics_text_5[] =
    "r.Lumen.DiffuseIndirect.Allow=0\n"
    "r.Lumen.Reflections.Allow=0\n"
    "r.SecondaryScreenPercentage.GameViewport=67\n";

#define SUM_LINE "; unchanged: "  /* the last line: a sum of all before it, so that a file somebody edited is known */

static unsigned int text_sum( const char *text, size_t size )
{
    unsigned int sum = 2166136261u;
    while (size--) sum = (sum ^ (unsigned char)*text++) * 16777619u;
    return sum;
}

static size_t make_user_ini( const struct ps4_engine *engine, int graphics, char *out, size_t size )
{
    size_t n = (size_t)snprintf( out, size,
        "; Written by WinePS4 as an Unreal Engine game starts, for that game: read by every one of them, after the game's\n"
        "; own settings. Lets it start on Direct3D 11%s.\n"
        "; Switches: the game's settings page, or Settings > Diagnostics. Change this file and WinePS4 leaves it alone;\n"
        "; delete it and WinePS4 writes it again.\n%s%s%s",
        graphics ? ", with graphics settings for the PS4" : "", d3d11_text, graphics ? graphics_text : "",
        graphics && engine->major != 4 ? graphics_text_5 : "" );
    return n + (size_t)snprintf( out + n, size - n, SUM_LINE "%08x\n", text_sum( out, n ) );
}

/* whether WinePS4 wrote the text and nobody has changed it since */
static int is_ours( const char *text, size_t size )
{
    const size_t tail = sizeof(SUM_LINE) - 1 + 9;
    char last[sizeof(SUM_LINE) + 9];

    if (!size || (size == sizeof(old_text) - 1 && !memcmp( text, old_text, size ))) return 1;
    if (size <= tail) return 0;
    snprintf( last, sizeof(last), SUM_LINE "%08x\n", text_sum( text, size - tail ) );
    return !memcmp( text + size - tail, last, tail );
}

enum { INI_LOOK, INI_WRITE, INI_CHANGE /* only one that is there */ };

/* The file for this game, with the graphics settings or without. One that somebody made or edited is left as it is, and
 * *theirs set. Returns whether Direct3D 11 may be asked for: the file has the line, or gets it. */
static int user_engine_ini( const struct ps4_engine *engine, int graphics, int how, int *theirs )
{
    static const char *const folders[] = { "AppData", "Local", "Unreal Engine", "Engine", "Config" };
    const char *user = getenv( "USER" );
    char path[512], text[2048], *buffer;
    size_t i, n, size;
    ssize_t got = 0;
    int fd, ok;

    if (theirs) *theirs = 0;
    n = (size_t)snprintf( path, sizeof(path), PREFIX "/drive_c/users/%s", user && *user ? user : "ps4" );
    if (n > 256) return 0;
    if (how == INI_WRITE) mkdir( path, 0777 );
    for (i = 0; i < sizeof(folders) / sizeof(folders[0]); i++)
    {
        n += (size_t)snprintf( path + n, sizeof(path) - n, "/%s", folders[i] );
        if (how == INI_WRITE) mkdir( path, 0777 );
    }
    snprintf( path + n, sizeof(path) - n, "/UserEngine.ini" );
    size = make_user_ini( engine, graphics, text, sizeof(text) );
    if ((fd = open( path, O_RDONLY | O_CLOEXEC )) >= 0)
    {
        if (!(buffer = malloc( 65537 ))) { close( fd ); return 0; }
        got = pread( fd, buffer, 65536, 0 );
        close( fd );
        if (got < 0) got = 0;
        if (!is_ours( buffer, (size_t)got ))
        {
            for (i = n = 0; i < (size_t)got; i++) if (buffer[i]) buffer[n++] = buffer[i];  /* (UTF-16's zeros left out) */
            buffer[n] = 0;
            ok = strstr( buffer, "D3D11TargetedShaderFormats" ) != NULL;
            free( buffer );
            if (theirs) *theirs = 1;
            return ok;
        }
        ok = (size_t)got == size && !memcmp( buffer, text, size );
        free( buffer );
        if (ok || how == INI_LOOK) return 1;
        /* (it couldn't be replaced: what is there has the line too, unless it is empty) */
        return write_file( path, text, size ) || got > 0;
    }
    return how != INI_WRITE || write_file( path, text, size );
}

int ps4_engine_graphics( const char *path, const struct ps4_engine *engine )
{
    char args[2] = "";
    struct own_settings own;
    int theirs;

    if (engine->kind != PS4_ENGINE_UNREAL) return 0;
    own = settings_of( path, engine, args, sizeof(args) );
    if (!own.on || !own.graphics) return 0;
    user_engine_ini( engine, 1, INI_LOOK, &theirs );
    return theirs ? -1 : 1;
}

void ps4_engine_off( const struct ps4_engine *engine )
{
    if (engine->kind == PS4_ENGINE_UNREAL && engine->launcher != 2) user_engine_ini( engine, 0, INI_CHANGE, NULL );
}

int ps4_engine_args( const char *path, const struct ps4_engine *engine, const char *have, int write, char *out, size_t size )
{
    static const char *const unreal_apis[] = { "-d3d11", "-dx11", "-d3d12", "-dx12", "-d3d10", "-dx10", "-vulkan", "-opengl*",
                                               "-sm4", "-sm6", "-es31", "-nullrhi", "-server" };
    static const char *const unity_apis_named[] = { "-force-d3d*", "-force-gl*", "-force-opengl", "-force-vulkan", "-nographics", "-batchmode" };
    const size_t len = strlen( have ), max = len + 2048;
    struct own_settings own;
    int d3d11 = 0, other = 0, count = 0, may, i;
    char *line;
    unsigned int k;

    out[0] = 0;
    if (!engine->kind || engine->launcher == 2 /* (the game gets them as it starts it) */ || !(line = malloc( max ))) return 0;
    memcpy( line, have, len + 1 );
    own = settings_of( path, engine, line, max );
    if (engine->kind == PS4_ENGINE_UNREAL)
    {
        d3d11 = has_option( line, "-d3d11" ) || has_option( line, "-dx11" );
        for (k = 2; k < sizeof(unreal_apis) / sizeof(unreal_apis[0]); k++) other |= has_option( line, unreal_apis[k] );
        /* (Unreal Engine 4 needs the file for the graphics settings only: every game of it has Direct3D 11) */
        may = user_engine_ini( engine, own.graphics, !write ? INI_LOOK : own.graphics || engine->major != 4 ? INI_WRITE : INI_CHANGE, NULL );
        if (!d3d11 && !other && !own.vkd3d && (may || engine->major == 4))
            count++, snprintf( out, size, "-d3d11" );
        if (engine->major == 5 && !own.cores && !has_option( line, "-corelimit=*" ))
            count++, snprintf( out + strlen( out ), size - strlen( out ), "%s-corelimit=5", out[0] ? " " : "" );
    }
    else if (engine->api_count && engine->apis[0] != 2 && !own.vkd3d)
    {
        for (i = 0; i < engine->api_count; i++) d3d11 |= engine->apis[i] == 2;
        for (k = 0; k < sizeof(unity_apis_named) / sizeof(unity_apis_named[0]); k++) other |= has_option( line, unity_apis_named[k] );
        if (d3d11 && !other) count++, snprintf( out, size, "-force-d3d11" );
    }
    free( line );
    return count;
}

unsigned short *ps4_engine_command_line( const char *path, const unsigned short *line, unsigned int len )
{
    struct ps4_engine engine;
    unsigned short *ret = NULL;
    char *have, args[256];
    unsigned int i, n;

    if (!path || !ps4_engine_detect( path, &engine )) return NULL;
    if (!ps4_engine_on( path, &engine ))
    {
        ps4_engine_off( &engine );
        return NULL;
    }
    if (!(have = malloc( len + 1 ))) return NULL;
    for (i = 0; i < len; i++) have[i] = line[i] && line[i] < 0x80 ? (char)line[i] : '?';
    have[len] = 0;
    if (ps4_engine_args( path, &engine, have, 1, args, sizeof(args) ) && (ret = malloc( (len + strlen( args ) + 2) * sizeof(*ret) )))
    {
        char name[64];
        memcpy( ret, line, len * sizeof(*ret) );
        ret[len] = ' ';
        for (n = 0; args[n]; n++) ret[len + 1 + n] = (unsigned char)args[n];
        ret[len + 1 + n] = 0;
        fprintf( stderr, "wineps4: %s: %s: started with %s (its settings page, or Settings > Diagnostics, turns this off)\n",
                 base_of( engine.program ), ps4_engine_name( &engine, name, sizeof(name) ), args );
    }
    free( have );
    return ret;
}
