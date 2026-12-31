/* Game engines (v01.57): port/ps4_engine.c on made-up game folders under /tmp/wineps4-engine.
 * Run from the repository root:
 *   clang -fsanitize=address,undefined -Iport/include tests/engine.c -o /tmp/engine && /tmp/engine
 * With programs as arguments, it says what it finds for those instead (nothing is written). */
#define PS4_ENGINE_DATA_DIR "/tmp/wineps4-engine/data"
#include "../port/ps4_engine.c"

#define TOP   "/tmp/wineps4-engine"
#define GAMES TOP "/games"

static int failures;

static void check( int ok, const char *what )
{
    printf( "%s  %s\n", ok ? "ok    " : "FAILED", what );
    failures += !ok;
}

static void put( const char *path, const void *data, size_t size, long long length )  /* length: the file's, with a hole */
{
    char folder[1024], *p;
    FILE *f;

    snprintf( folder, sizeof(folder), "%s", path );
    for (p = folder + 1; (p = strchr( p, '/' )); p++) *p = 0, mkdir( folder, 0777 ), *p = '/';
    if (!(f = fopen( path, "wb" ))) { perror( path ); exit( 2 ); }
    fwrite( data, 1, size, f );
    fclose( f );
    if (length > (long long)size && truncate( path, length )) perror( path );
}
static void text( const char *path, const char *s ) { put( path, s, strlen( s ), 0 ); }

static uint8_t pe[0x1000];
static void w16( size_t at, unsigned int v ) { pe[at] = (uint8_t)v, pe[at + 1] = (uint8_t)(v >> 8); }
static void w32( size_t at, unsigned int v ) { w16( at, v ), w16( at + 2, v >> 16 ); }
static size_t wide( size_t at, const char *s ) { for (; *s; s++, at += 2) w16( at, (uint8_t)*s ); return at; }

/* a 64-bit program: its stack, its version (a.b.c.d, and a ProductVersion text) and its resource 201 */
static size_t make_pe( unsigned int stack, const unsigned int v[4], const char *product, const char *rcdata )
{
    const size_t rsrc = 0x400, va = 0x2000;
    size_t at;
    unsigned int k, types = 0, dir = 0x40;

    memset( pe, 0, sizeof(pe) );
    pe[0] = 'M', pe[1] = 'Z', w32( 0x3c, 0x80 );
    memcpy( pe + 0x80, "PE\0\0", 4 );
    w16( 0x84, 0x8664 ), w16( 0x86, 1 ), w16( 0x94, 240 );
    w16( 0x98, 0x20b ), w32( 0x98 + 72, stack ), w32( 0x98 + 108, 16 ), w32( 0x98 + 128, va ), w32( 0x98 + 132, 0xc00 );
    memcpy( pe + 0x188, ".rsrc", 5 ), w32( 0x188 + 8, 0xc00 ), w32( 0x188 + 12, va ), w32( 0x188 + 16, 0xc00 ), w32( 0x188 + 20, rsrc );
    for (k = 0; k < 2; k++)
    {
        const size_t data = k ? 0x400 : 0x200;
        size_t size = 0;
        if (k ? !v : !rcdata) continue;
        w32( rsrc + 16 + 8 * types, k ? 16 : 10 ), w32( rsrc + 20 + 8 * types, 0x80000000 | dir ), types++;
        w16( rsrc + dir + 14, 1 ), w32( rsrc + dir + 16, k ? 1 : 201 ), w32( rsrc + dir + 20, 0x80000000 | (dir + 0x20) );
        w16( rsrc + dir + 0x20 + 14, 1 ), w32( rsrc + dir + 0x30, 1033 ), w32( rsrc + dir + 0x34, dir + 0x40 );
        if (!k) size = wide( rsrc + data, rcdata ) + 2 - (rsrc + data);
        else
        {
            at = rsrc + data;
            w32( at + 40, 0xfeef04bd ), w32( at + 48, v[0] << 16 | v[1] ), w32( at + 52, v[2] << 16 | v[3] );
            size = (product ? wide( at + 96, product ) : at + 96) + 2 - at;
        }
        w32( rsrc + dir + 0x40, (unsigned int)(va + data) ), w32( rsrc + dir + 0x44, (unsigned int)size );
        dir += 0x60;
    }
    w16( rsrc + 14, types );
    return sizeof(pe);
}

static void program( const char *path, long long length, unsigned int stack, const char *product, unsigned int a, unsigned int b,
                     unsigned int c, unsigned int d, const char *rcdata )
{
    const unsigned int v[4] = { a, b, c, d };
    put( path, pe, make_pe( stack, v, product, rcdata ), length );
}

static uint8_t assets[20000];
static void le_put( size_t at, size_t x ) { int i; for (i = 0; i < 4; i++, x >>= 8) assets[at + i] = (uint8_t)x; }

/* a globalgamemanagers of `format` with one BuildSettings object: the version, a token, the older maps, the graphics */
static void unity_file( const char *path, int format, const char *version, const int *apis, int count, int maps )
{
    size_t o = format >= 22 ? 48 : 20, meta, data = 4096, p;
    int i;
    memset( assets, 0, sizeof(assets) );
    assets[11] = (uint8_t)format;
    assets[format >= 22 ? 38 : 14] = (uint8_t)(data >> 8);
    strcpy( (char *)assets + o, version );
    o += strlen( version ) + 1;
    le_put( o, 19 ), o += 5;
    le_put( o, 3 ), o += 4;
    le_put( o, 129 ), o += 23;
    le_put( o, 114 ), o += 39;
    le_put( o, 141 ), o += 23;
    le_put( o, 1 ), o += 4;
    o = (o + 3) & ~(size_t)3;
    meta = o;
    /* the object: 200 scenes' names' worth, then what matters */
    p = data + 9000;
    le_put( p, strlen( version ) ), memcpy( assets + p + 4, version, strlen( version ) ), p += 4 + ((strlen( version ) + 3) & ~(size_t)3);
    le_put( p, 5 ), memcpy( assets + p + 4, "token", 5 ), p += 12;
    if (maps) le_put( p, 2 ), p += 4 + 40, le_put( p, 1 ), p += 4 + 32;
    le_put( p, (size_t)count ), p += 4;
    for (i = 0; i < count; i++, p += 4) le_put( p, (size_t)apis[i] );
    le_put( meta, 11 );
    le_put( meta + 8, 0 );
    if (format >= 22) le_put( meta + 16, p - data ), le_put( meta + 20, 2 );
    else le_put( meta + 12, p - data ), le_put( meta + 16, 2 );
    put( path, assets, p, 0 );
}

static struct ps4_engine e;
static const char *name( void ) { static char n[64]; return ps4_engine_name( &e, n, sizeof(n) ); }
static int finds( const char *path, const char *expected )
{
    ps4_engine_detect( path, &e );
    if (!strcmp( name(), expected )) return 1;
    printf( "        %s: \"%s\", not \"%s\"\n", path, name(), expected );
    return 0;
}
static int adds( const char *path, const char *have, const char *expected )
{
    char args[256];
    ps4_engine_detect( path, &e );
    if (!ps4_engine_on( path, &e )) strcpy( args, "off" );
    else ps4_engine_args( path, &e, have, 0, args, sizeof(args) );
    if (!strcmp( args, expected )) return 1;
    printf( "        %s: \"%s\", not \"%s\"\n", path, args, expected );
    return 0;
}
static void profile( const char *exe, const char *s )
{
    char path[512];
    snprintf( path, sizeof(path), PS4_ENGINE_DATA_DIR "/profiles/%s.ini", exe );
    if (s) text( path, s );
    else unlink( path );
}

#define U5     GAMES "/Five/Fancy/Binaries/Win64/Fancy-Win64-Shipping.exe"
#define USER_INI PREFIX "/drive_c/users/ps4/AppData/Local/Unreal Engine/Engine/Config/UserEngine.ini"

static int same_line( const char *path, const char *before, const char *after )
{
    unsigned short in[256], *out;
    unsigned int n, i;
    int ok;

    for (n = 0; before[n]; n++) in[n] = (unsigned char)before[n];
    in[0] = 0x416;  /* (a letter that isn't ASCII stays) */
    out = ps4_engine_command_line( path, in, n );
    if (!after) { ok = !out; free( out ); return ok; }
    if (!out) return 0;
    ok = out[0] == 0x416;
    for (i = 1; ok && (after[i] || out[i]); i++) ok = out[i] == (unsigned char)after[i];
    free( out );
    return ok;
}

static char ini[8192];
static const char *user_ini( void )  /* the file's text, "" when there is none */
{
    FILE *f = fopen( USER_INI, "r" );
    size_t n = f ? fread( ini, 1, sizeof(ini) - 1, f ) : 0;
    if (f) fclose( f );
    ini[n] = 0;
    return ini;
}
static int has( const char *part ) { return strstr( user_ini(), part ) != NULL; }

/* (v01.61) graphics settings for the PS4: the file each start leaves */
static void test_graphics( void )
{
    static const char *const four = GAMES "/Four4/Tag/Binaries/Win64/Tag-Win64-Shipping.exe";
    char mine[8192];

    program( four, 60 << 20, 0xb71000, "1.0.2", 1, 0, 2, 0, NULL );
    text( GAMES "/Four4/Tag/Content/x", "" );
    program( GAMES "/Four4/Engine/Binaries/Win64/CrashReportClient.exe", 0, 0, "++UE4+Release-4.27", 4, 27, 2, 0, NULL );
    unsetenv( "WINEPS4_ENGINE_GRAPHICS" );
    unlink( USER_INI );
    ps4_engine_detect( U5, &e );
    check( ps4_engine_graphics( U5, &e ) == 1 && access( USER_INI, F_OK ), "graphics settings: on at first, asking writes nothing" );
    check( same_line( U5, "\"X\"", "\"X\" -d3d11 -corelimit=5" ) && has( "\nr.BloomQuality=0\n" ) && has( "\n[SystemSettings]\n" ) &&
           has( "GameViewport=67\n" ) && has( "\n+D3D11TargetedShaderFormats=PCD3D_SM5\n" ), "an Unreal Engine 5 game's start writes them" );
    strcpy( mine, user_ini() );
    check( same_line( U5, "\"X\"", "\"X\" -d3d11 -corelimit=5" ) && !strcmp( mine, user_ini() ), "the next start leaves the same" );
    check( same_line( four, "\"X\"", "\"X\" -d3d11" ) && has( "r.BloomQuality=0" ) && !has( "GameViewport" ) && !has( "Lumen" ), "an Unreal Engine 4 game gets its own" );

    profile( "fancy-win64-shipping.exe", "[env]\nWINEPS4_ENGINE_GRAPHICS=0\n" );
    check( adds( U5, "", "-d3d11 -corelimit=5" ) && !ps4_engine_graphics( U5, &e ), "off for one game: the page" );
    check( same_line( U5, "\"X\"", "\"X\" -d3d11 -corelimit=5" ) && !has( "SystemSettings" ) && has( "D3D11TargetedShaderFormats" ), "its start takes them out, Direct3D 11 stays" );
    check( same_line( four, "\"X\"", "\"X\" -d3d11" ) && has( "r.BloomQuality=0" ), "the other game's start brings them back" );
    profile( "fancy-win64-shipping.exe", "[env]\nWINEPS4_ENGINE_DEFAULTS=0\n" );
    ps4_engine_detect( U5, &e );
    check( !ps4_engine_graphics( U5, &e ) && same_line( U5, "\"X\"", NULL ) && !has( "SystemSettings" ), "all of the engine's settings off for it: neither" );
    unlink( USER_INI );
    check( same_line( U5, "\"X\"", NULL ) && access( USER_INI, F_OK ), "and no file is made for it" );
    setenv( "WINEPS4_ENGINE_GRAPHICS", "0", 1 );
    profile( "fancy-win64-shipping.exe", NULL );
    check( same_line( four, "\"X\"", "\"X\" -d3d11" ) && access( USER_INI, F_OK ), "off for every game: Unreal Engine 4 needs no file" );
    check( same_line( U5, "\"X\"", "\"X\" -d3d11 -corelimit=5" ) && !has( "SystemSettings" ) && has( "D3D11TargetedShaderFormats" ), "5 has the one line" );
    profile( "fancy-win64-shipping.exe", "[env]\nWINEPS4_ENGINE_GRAPHICS=\n" );
    check( same_line( U5, "\"X\"", "\"X\" -d3d11 -corelimit=5" ) && has( "r.BloomQuality=0" ), "and on for one" );
    profile( "fancy-win64-shipping.exe", NULL );
    unsetenv( "WINEPS4_ENGINE_GRAPHICS" );

    text( USER_INI, old_text );
    check( same_line( U5, "\"X\"", "\"X\" -d3d11 -corelimit=5" ) && has( "r.BloomQuality=0" ), "v01.57's file is replaced" );
    strcpy( mine, user_ini() );
    *strstr( mine, "67" ) = '8';
    text( USER_INI, mine );
    ps4_engine_detect( U5, &e );
    check( ps4_engine_graphics( U5, &e ) == -1 && same_line( U5, "\"X\"", "\"X\" -d3d11 -corelimit=5" ) && !strcmp( mine, user_ini() ), "one value changed by hand: it stays" );
    ps4_engine_off( &e );
    check( !strcmp( mine, user_ini() ), "with the settings off too" );
    strcpy( mine, old_text ), strcat( mine, "r.ShadowQuality=1\n" );
    text( USER_INI, mine );
    check( same_line( U5, "\"X\"", "\"X\" -d3d11 -corelimit=5" ) && !strcmp( mine, user_ini() ), "a line added to v01.57's: it stays" );
    text( USER_INI, "" );
    check( same_line( U5, "\"X\"", "\"X\" -d3d11 -corelimit=5" ) && has( "r.BloomQuality=0" ), "an empty one is written" );
    unlink( USER_INI );
}

/* (v01.65) the DLLs beside a game that go before Wine's own */
static void test_dlls( void )
{
    static const unsigned int v[4] = { 1, 2, 3, 4 };
    const char *const game = GAMES "/Dlls/Game.exe";
    char out[2048], small[24];
    size_t n;
    int count;

    mkdir( GAMES "/Dlls", 0777 );
    program( game, 300000, 0x100000, "A game", 1, 0, 0, 0, NULL );
    check( !ps4_game_dlls( game, out, sizeof(out) ) && !out[0], "no DLLs: none" );
    n = make_pe( 0x100000, v, "A fan patch", NULL );
    put( GAMES "/Dlls/DInput8.dll", pe, n, 0 );
    put( GAMES "/Dlls/xinput1_3.dll", pe, n, 0 );       /* the controller stays Wine's */
    put( GAMES "/Dlls/steam_api.dll", pe, n, 0 );
    n = make_pe( 0x100000, v, "Microsoft Corporation", NULL );
    put( GAMES "/Dlls/dsound.dll", pe, n, 0 );          /* Windows' own copy: Wine's */
    put( GAMES "/Dlls/MSVCP140.dll", pe, n, 0 );        /* the runtime is Microsoft's, and the game's */
    count = ps4_game_dlls( game, out, sizeof(out) );
    check( count == 2 && strstr( out, "dinput8=n,b" ) && strstr( out, "msvcp140=n,b" ) && strlen( out ) == 24, "a mod's and the runtime" );
    n = make_pe( 0x100000, v, "A fan patch", NULL );
    w16( le32( pe + 0x3c ) + 4, le16( pe + le32( pe + 0x3c ) + 4 ) == 0x8664 ? 0x14c : 0x8664 );
    put( GAMES "/Dlls/winmm.dll", pe, n, 0 );
    text( GAMES "/Dlls/version.dll", "not a program" );
    check( ps4_game_dlls( game, out, sizeof(out) ) == 2, "one for the other processor, and one that is none: left out" );
    check( ps4_game_dlls( game, small, sizeof(small) ) == 1 && strlen( small ) < sizeof(small), "a short buffer holds whole names" );
    check( !ps4_game_dlls( "C:\\windows\\system32\\notepad.exe", out, sizeof(out) ) && !out[0], "none in Windows' folder" );
    check( !ps4_game_dlls( GAMES "/Dlls/none.exe", out, sizeof(out) ), "none for a program that is not there" );
}

int main( int argc, char **argv )
{
    static const int dx12_first[] = { 18, 2 }, dx11_first[] = { 2, 18 }, vulkan_only[] = { 21 }, not_apis[] = { 77, 2 };
    char buffer[4096] = "";
    int i;
    FILE *f;

    setvbuf( stdout, NULL, _IONBF, 0 );
    if (argc > 1)
    {
        for (i = 1; i < argc; i++)
        {
            char args[256];
            const char *stack;
            ps4_engine_detect( argv[i], &e );
            ps4_engine_args( argv[i], &e, "", 0, args, sizeof(args) );
            stack = ps4_engine_stack_kb( &e );
            printf( "%s\n    %s%s; graphics", argv[i], e.kind ? name() : "no known engine", e.launcher == 1 ? " (its launcher)" : e.launcher ? " (next to it)" : "" );
            for (int k = 0; k < e.api_count; k++) printf( " %d", e.apis[k] );
            printf( "; adds \"%s\"; stacks %s; program %s\n", args, stack ? stack : "-", e.program );
        }
        return 0;
    }
    if (system( "rm -rf " TOP )) return 2;
    unsetenv( "WINEPS4_ENGINE_DEFAULTS" ), unsetenv( "WINEPS4_ENGINE_GRAPHICS" ), unsetenv( "WINEPS4_PROFILES" ), unsetenv( "USER" ), unsetenv( "WINEPS4_VKD3D_VERSION" ), unsetenv( "WINEPS4_CPU_COUNT" );
    mkdir( TOP, 0777 ), mkdir( PS4_ENGINE_DATA_DIR, 0777 ), mkdir( PREFIX, 0777 ), mkdir( PREFIX "/drive_c", 0777 );
    mkdir( PREFIX "/drive_c/users", 0777 );  /* (its own folder in there: made when it is needed) */

    /* Unreal Engine 5: a launcher that names the game's program, the program with the engine's version in its texts */
    program( GAMES "/Five/Fancy.exe", 300 << 10, 0xb71000, NULL, 5, 6, 1, 0, "Fancy\\Binaries\\Win64\\Fancy-Win64-Shipping.exe" );
    program( U5, 100 << 20, 0xb71000, "++UE5+Release-5.6-CL-1", 1, 0, 0, 0, NULL );
    text( GAMES "/Five/Fancy/Content/Paks/global.ucas", "" );
    text( GAMES "/Five/Engine/x", "" );
    check( finds( U5, "Unreal Engine 5.6" ) && !e.launcher && e.big_stacks && !strcmp( e.program, U5 ), "Unreal Engine 5: the version from its texts" );
    check( finds( GAMES "/Five/Fancy.exe", "Unreal Engine 5.6" ) && e.launcher == 1 && !strcmp( e.program, U5 ), "its launcher, and the program that starts" );
    check( adds( U5, "", "-d3d11 -corelimit=5" ), "it gets Direct3D 11 and fewer workers" );
    check( adds( GAMES "/Five/Fancy.exe", "", "-d3d11 -corelimit=5" ), "its launcher too, which passes them on" );
    check( adds( U5, "\"C:\\Fancy.exe\" Fancy -D3D11 -corelimit=3", "" ), "nothing that is there already, whatever its case" );
    check( adds( U5, "Fancy -d3d12", "-corelimit=5" ), "Direct3D 12 when asked for stays" );
    check( adds( U5, "Fancy -d3d11x -nod3d12", "-d3d11 -corelimit=5" ), "another option with the same start is another" );
    check( !strcmp( ps4_engine_stack_kb( &e ), "2048" ), "2 MiB stacks" );

    /* the player's own settings */
    profile( "fancy-win64-shipping.exe", "[args]\n-vulkan\n" );
    check( adds( U5, "", "-corelimit=5" ), "the game's settings choose Vulkan" );
    profile( "fancy-win64-shipping.exe", "[env]\nWINEPS4_VKD3D_VERSION=vkd3d-proton-3.0\nWINEPS4_CPU_COUNT=4\n" );
    check( adds( U5, "", "" ), "VKD3D-Proton and a number of cores in its settings" );
    profile( "fancy-win64-shipping.exe", NULL );
    setenv( "WINEPS4_VKD3D_VERSION", "vkd3d-proton-3.0", 1 ), setenv( "WINEPS4_CPU_COUNT", "4", 1 );
    check( adds( U5, "", "" ), "the same chosen for every program" );
    profile( "fancy-win64-shipping.exe", "[env]\nWINEPS4_VKD3D_VERSION=\nWINEPS4_CPU_COUNT=\n" );
    check( adds( U5, "", "-d3d11 -corelimit=5" ), "and not for this one" );
    unsetenv( "WINEPS4_VKD3D_VERSION" ), unsetenv( "WINEPS4_CPU_COUNT" );
    profile( "fancy-win64-shipping.exe", "[env]\nWINEPS4_ENGINE_DEFAULTS=0\n" );
    check( adds( U5, "", "off" ) && adds( GAMES "/Five/Fancy.exe", "", "off" ), "off for this game: its launcher as well" );
    profile( "fancy-win64-shipping.exe", NULL );
    profile( "fancy.exe", "[env]\nWINEPS4_ENGINE_DEFAULTS=0\n" );
    check( adds( GAMES "/Five/Fancy.exe", "", "off" ) && adds( U5, "", "-d3d11 -corelimit=5" ), "off for its launcher" );
    profile( "fancy.exe", NULL );
    setenv( "WINEPS4_ENGINE_DEFAULTS", "0", 1 );
    check( adds( U5, "", "off" ), "off for every game" );
    profile( "fancy-win64-shipping.exe", "[env]\nWINEPS4_ENGINE_DEFAULTS=\n" );
    check( adds( U5, "", "-d3d11 -corelimit=5" ), "and on for this one" );
    profile( "fancy-win64-shipping.exe", NULL );
    unsetenv( "WINEPS4_ENGINE_DEFAULTS" );

    /* the user's file Unreal Engine 5 needs for -d3d11 */
    check( access( USER_INI, F_OK ), "asking writes nothing" );
    check( same_line( U5, "\"X\" Fancy", "\"X\" Fancy -d3d11 -corelimit=5" ), "a Windows program starts it: its command line" );
    if ((f = fopen( USER_INI, "r" ))) buffer[fread( buffer, 1, sizeof(buffer) - 1, f )] = 0, fclose( f );
    check( strstr( buffer, "\n[/Script/WindowsTargetPlatform.WindowsTargetSettings]\n+D3D11TargetedShaderFormats=PCD3D_SM5\n" ) != NULL, "UserEngine.ini written" );
    check( same_line( U5, "\"X\" Fancy -d3d11 -corelimit=5", NULL ), "the options its launcher passed on aren't added again" );
    text( USER_INI, "[SystemSettings]\nr.ShadowQuality=1\n" );
    check( adds( U5, "", "-corelimit=5" ), "a user's own UserEngine.ini without the line: no -d3d11, which would stop the game" );
    check( same_line( U5, "\"X\"", "\"X\" -corelimit=5" ) && file_size( USER_INI ) == 35, "and it stays as it is" );
    memset( buffer, 0, sizeof(buffer) ), memcpy( buffer, "\xff\xfe", 2 );
    for (i = 0; "+D3D11TargetedShaderFormats=PCD3D_SM5"[i]; i++) buffer[2 + 2 * i] = "+D3D11TargetedShaderFormats=PCD3D_SM5"[i];
    put( USER_INI, buffer, (size_t)(2 + 2 * i), 0 );
    check( adds( U5, "", "-d3d11 -corelimit=5" ), "one in UTF-16 with it" );
    unlink( USER_INI );

    test_graphics();

    /* where it is: a Windows path, case, drives */
    check( finds( "Z:\\tmp\\wineps4-engine\\GAMES\\five\\fancy\\binaries\\win64\\fancy-win64-shipping.exe", "Unreal Engine 5.6" ), "a Windows path in another case" );
    symlink( GAMES, PREFIX "/drive_c/Games" );
    mkdir( PREFIX "/dosdevices", 0777 ), symlink( GAMES, PREFIX "/dosdevices/d:" );
    check( finds( "C:\\games\\Five\\Fancy.exe", "Unreal Engine 5.6" ) && finds( "D:/Five/Fancy.exe", "Unreal Engine 5.6" ), "on C: and on D:" );
    check( finds( "E:\\Five\\Fancy.exe", "" ) && finds( "C:\\windows\\explorer.exe", "" ) && finds( "", "" ) && finds( "x.exe", "" ), "no such drive, Windows' own, no path" );

    /* Unreal Engine 4: names and versions of the studio's own */
    program( GAMES "/Four/Tag/Binaries/Win64/Tag-Win64-Shipping.exe", 60 << 20, 0xb71000, "1.0.2", 1, 0, 2, 0, NULL );
    text( GAMES "/Four/Tag/Content/x", "" );
    program( GAMES "/Four/Engine/Binaries/Win64/CrashReportClient.exe", 0, 0, "++UE4+Release-4.27", 4, 27, 2, 0, NULL );
    check( finds( GAMES "/Four/Tag/Binaries/Win64/Tag-Win64-Shipping.exe", "Unreal Engine 4.27.2" ), "Unreal Engine 4: the version from its crash reporter" );
    check( adds( GAMES "/Four/Tag/Binaries/Win64/Tag-Win64-Shipping.exe", "", "-d3d11" ), "Direct3D 11 only" );
    check( finds( GAMES "/Four/Engine/Binaries/Win64/CrashReportClient.exe", "" ), "the crash reporter is no game" );
    program( GAMES "/Four/Start.exe", 1 << 20, 0, NULL, 1, 0, 0, 0, NULL );
    check( finds( GAMES "/Four/Start.exe", "Unreal Engine 4.27.2" ) && e.launcher == 2 && adds( GAMES "/Four/Start.exe", "", "" ), "a program of another kind next to it: known, given nothing" );
    program( GAMES "/Sand/Face/Binaries/Win64/Andreas.exe", 90 << 20, 0xb71000, "1.0", 1, 0, 0, 1, NULL );
    program( GAMES "/Sand/Face/Binaries/Win64/helper.exe", 1 << 20, 0, NULL, 1, 0, 0, 1, NULL );
    text( GAMES "/Sand/Face/Content/x", "" ), text( GAMES "/Sand/Engine/Extras/Redist/en-us/UE4PrereqSetup_x64.exe", "" );
    check( finds( GAMES "/Sand/Face/Binaries/Win64/Andreas.exe", "Unreal Engine 4" ), "a name without -Shipping, its generation from the prerequisites" );
    check( finds( GAMES "/Sand/Face/Binaries/Win64/helper.exe", "" ), "a small program next to it is no game" );
    program( GAMES "/Old/Binaries/Win64/Old.exe", 60 << 20, 0, NULL, 1, 0, 0, 0, NULL );
    text( GAMES "/Old/OldGame/Content/x", "" ), text( GAMES "/Old/Engine/x", "" );
    check( finds( GAMES "/Old/Binaries/Win64/Old.exe", "" ), "Unreal Engine 3 is another" );
    program( GAMES "/Toc/T/Binaries/Win64/T-Win64-Shipping.exe", 60 << 20, 0x100000, "1", 1, 0, 0, 0, NULL );
    memset( buffer, 0, 200 ), memcpy( buffer, "-==--==--==--==-\x08", 17 );
    put( GAMES "/Toc/T/Content/Paks/global.utoc", buffer, 200, 0 );
    check( finds( GAMES "/Toc/T/Binaries/Win64/T-Win64-Shipping.exe", "Unreal Engine 5" ) && !ps4_engine_stack_kb( &e ), "the generation from its archives, small stacks left alone" );

    /* Unity */
    program( GAMES "/U/Farm.exe", 0, 0x100000, NULL, 2022, 3, 62, 0, NULL );
    text( GAMES "/U/UnityPlayer.dll", "x" ), text( GAMES "/U/GameAssembly.dll", "x" );
    unity_file( GAMES "/U/Farm_Data/globalgamemanagers", 22, "2022.3.62f2", dx11_first, 2, 0 );
    check( finds( GAMES "/U/Farm.exe", "Unity 2022.3.62f2 (IL2CPP)" ) && e.api_count == 2 && adds( GAMES "/U/Farm.exe", "", "" ), "Unity, Direct3D 11 first: nothing to add" );
    unity_file( GAMES "/U/Farm_Data/globalgamemanagers", 22, "6000.0.59f2", dx12_first, 2, 0 );
    check( finds( GAMES "/U/Farm.exe", "Unity 6000.0.59f2 (IL2CPP)" ) && adds( GAMES "/U/Farm.exe", "", "-force-d3d11" ), "Direct3D 12 first: -force-d3d11" );
    check( adds( GAMES "/U/Farm.exe", "-force-vulkan", "" ), "unless told otherwise" );
    unity_file( GAMES "/U/Farm_Data/globalgamemanagers", 22, "6000.0.59f2", vulkan_only, 1, 0 );
    check( adds( GAMES "/U/Farm.exe", "", "" ) && e.api_count == 1, "Vulkan only: left alone" );
    unity_file( GAMES "/U/Farm_Data/globalgamemanagers", 22, "6000.0.59f2", not_apis, 2, 0 );
    check( finds( GAMES "/U/Farm.exe", "Unity 6000.0.59f2 (IL2CPP)" ) && !e.api_count, "numbers that are no graphics: not known" );
    unity_file( GAMES "/U/Farm_Data/globalgamemanagers", 17, "2017.4.1f1", dx12_first, 2, 1 );
    unlink( GAMES "/U/GameAssembly.dll" );
    check( finds( GAMES "/U/Farm.exe", "Unity 2017.4.1f1 (Mono)" ) && e.api_count == 2 && e.apis[0] == 18, "an older one, with the maps" );
    f = fopen( GAMES "/U/Farm_Data/globalgamemanagers", "r" );
    i = (int)fread( buffer, 1, 300, f ), fclose( f );
    check( i == 300, "read" );
    unlink( GAMES "/U/Farm_Data/globalgamemanagers" );
    memset( buffer, '.', 100 ), memcpy( buffer, "UnityFS\0\0\0\0\010" "5.x.x\0" "2021.3.9f1", 29 );
    put( GAMES "/U/Farm_Data/data.unity3d", buffer, 100, 0 );
    check( finds( GAMES "/U/Farm.exe", "Unity 2021.3.9f1 (Mono)" ), "one archive" );

    /* damaged and cut files: nothing is known, nothing breaks */
    for (i = 0; i < 4096; i += 37) put( U5, pe, (size_t)i, 0 ), ps4_engine_detect( U5, &e );
    srand( 1 );
    for (i = 0; i < 20000; i++)
    {
        make_pe( 0xb71000, (const unsigned int[]){ 1, 2, 3, 4 }, "++UE5+Release-5.6", "a\\b.exe" );
        for (int k = 0; k < 6; k++) pe[rand() % 0x900] = (uint8_t)rand();
        put( GAMES "/Five/Fancy.exe", pe, sizeof(pe), 0 );
        ps4_engine_detect( GAMES "/Five/Fancy.exe", &e );
    }
    unlink( GAMES "/U/Farm_Data/data.unity3d" );
    unity_file( GAMES "/U/Farm_Data/globalgamemanagers", 22, "6000.0.59f2", dx12_first, 2, 1 );
    {
        static uint8_t whole[20000], cut[20000];
        size_t n;
        f = fopen( GAMES "/U/Farm_Data/globalgamemanagers", "rb" ), n = fread( whole, 1, sizeof(whole), f ), fclose( f );
        for (i = 0; i < 20000; i++)
        {
            const size_t range = i & 1 ? 200 : n;
            memcpy( cut, whole, n );
            for (int k = 0; k < 4; k++) cut[rand() % range] = (uint8_t)rand();
            put( GAMES "/U/Farm_Data/globalgamemanagers", cut, i % 7 ? n : (size_t)rand() % n, 0 );
            ps4_engine_detect( GAMES "/U/Farm.exe", &e );
        }
    }
    check( 1, "damaged files" );
    test_dlls();
    if (system( "rm -rf " TOP )) return 2;
    printf( failures ? "%d FAILED\n" : "all as expected\n", failures );
    return failures != 0;
}
