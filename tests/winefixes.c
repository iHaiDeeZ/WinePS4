/* WinePS4's test of fixes taken from newer Wine (v01.57): what Wine's own conformance tests don't
 * show, or show only with changes that Wine 11.0 doesn't have. A console program, 64- and 32-bit:
 *
 *   winefixes.exe           every check, one line each, then the number that failed (also the exit code)
 *   winefixes.exe <name>    one check
 *
 * Each check but the two of atoms fails (or crashes, or never ends) with the DLLs of v01.56. "time" lines
 * only measure. On a PC the icon check needs a display driver that leaves the icons' bitmaps alone, as the
 * PS4's does (registry: HKCU\Software\Wine\Drivers, Graphics = null).
 *
 *   x86_64-w64-mingw32-gcc -O1 -Wall -o winefixes.exe winefixes.c -lgdi32 -luser32
 *   winegcc -b i686-windows -mconsole -o winefixes32.exe winefixes.c -lgdi32 -luser32 */
#define WINVER 0x0a00
#define _WIN32_WINNT 0x0a00
#define COBJMACROS
#include <windows.h>
#include <mmsystem.h>
#include <d3d11.h>
#include <stdio.h>
#include <time.h>

static int failures;

static void check( const char *name, int good )
{
    printf( "%s %s\n", good ? "pass" : "FAIL", name );
    fflush( stdout );
    if (!good) failures++;
}

static double seconds(void)
{
    LARGE_INTEGER now, freq;
    QueryPerformanceCounter( &now );
    QueryPerformanceFrequency( &freq );
    return (double)now.QuadPart / freq.QuadPart;
}

static void *proc( const char *dll, const char *name )
{
    HMODULE module = LoadLibraryA( dll );
    return module ? (void *)GetProcAddress( module, name ) : NULL;
}

/* runs func in a thread, FALSE when it hasn't ended after ms */
static BOOL ends( LPTHREAD_START_ROUTINE func, void *arg, DWORD ms, DWORD *ret )
{
    HANDLE thread = CreateThread( NULL, 0, func, arg, 0, NULL );
    BOOL done = !WaitForSingleObject( thread, ms );
    if (done) GetExitCodeThread( thread, ret );
    CloseHandle( thread );
    return done;
}

static void test_exports(void)
{
    static const struct { const char *dll, *name; } list[] =
    {
        { "kernel32.dll", "SetThreadpoolTimerEx" },
        { "kernel32.dll", "PssCaptureSnapshot" },
        { "kernel32.dll", "PssFreeSnapshot" },
        { "kernel32.dll", "PssQuerySnapshot" },
    };
    char line[200];
    int i;

    for (i = 0; i < sizeof(list) / sizeof(list[0]); i++)
    {
        sprintf( line, "export %s", list[i].name );
        check( line, proc( list[i].dll, list[i].name ) != NULL );
    }
}

static void test_strings(void)
{
    int (WINAPI *cmp)( const WCHAR *, const WCHAR *, int ) = proc( "shlwapi.dll", "StrCmpNW" );
    WCHAR a[8] = L"ab\0cd", b[8] = L"ab\0xy";
    check( "StrCmpNW stops at the end of the strings", cmp && cmp( a, b, 5 ) == 0 );
}

static void test_files(void)
{
    WCHAR temp[MAX_PATH], dir[MAX_PATH + 16], dir2[MAX_PATH + 16], mask[MAX_PATH + 32], file[MAX_PATH + 32];
    WIN32_FIND_DATAW data;
    HANDLE find, h;
    BOOL ret;

    GetTempPathW( MAX_PATH, temp );
    swprintf( dir, MAX_PATH + 16, L"%lswfixdir", temp );
    swprintf( dir2, MAX_PATH + 16, L"%lswfixdir2", temp );
    swprintf( mask, MAX_PATH + 32, L"%ls\\*", dir );
    swprintf( file, MAX_PATH + 32, L"%lswfix.txt", temp );
    RemoveDirectoryW( dir );
    RemoveDirectoryW( dir2 );
    CreateDirectoryW( dir, NULL );

    find = FindFirstFileW( mask, &data );
    ret = MoveFileW( dir, dir2 );
    check( "a folder is renamed while FindFirstFile is open on it", find != INVALID_HANDLE_VALUE && ret );
    FindClose( find );
    if (ret) MoveFileW( dir2, dir );

    h = CreateFileW( file, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL );
    CloseHandle( h );
    ret = ReplaceFileW( dir, file, NULL, 0, NULL, NULL );
    check( "ReplaceFile refuses a folder", !ret );
    DeleteFileW( file );
    DeleteFileW( dir );
    RemoveDirectoryW( dir );
}

static HWND make_window(void)
{
    return CreateWindowA( "static", "winefixes", WS_OVERLAPPEDWINDOW, 0, 0, 100, 100, 0, 0, 0, NULL );
}

static void test_property(void)
{
    HWND hwnd = make_window();
    WCHAR name[32];
    ATOM atom;

    SetPropW( hwnd, (const WCHAR *)0xc000, (HANDLE)0xdead );
    check( "a window property set by number", GetPropW( hwnd, (const WCHAR *)0xc000 ) == (HANDLE)0xdead );

    /* (right in v01.56 too: the fix above must leave the program's own atom alone) */
    atom = GlobalAddAtomW( L"winefixes one" );
    SetPropW( hwnd, (const WCHAR *)(ULONG_PTR)atom, (HANDLE)1 );
    SetPropW( hwnd, L"winefixes one", (HANDLE)2 );
    RemovePropW( hwnd, L"winefixes one" );
    check( "a property set by number, then by name, leaves the atom", GlobalGetAtomNameW( atom, name, 32 ) );
    GlobalDeleteAtom( atom );
    atom = GlobalAddAtomW( L"winefixes two" );
    SetPropW( hwnd, L"winefixes two", (HANDLE)1 );
    SetPropW( hwnd, (const WCHAR *)(ULONG_PTR)atom, (HANDLE)2 );
    RemovePropW( hwnd, L"winefixes two" );
    GlobalDeleteAtom( atom );
    check( "a property set by name, then by number, keeps no atom", !GlobalGetAtomNameW( atom, name, 32 ) );
    DestroyWindow( hwnd );
}

static void test_icon(void)
{
    HWND hwnd = make_window();
    HICON icon[2] = { LoadIconA( 0, (char *)IDI_APPLICATION ), LoadIconA( 0, (char *)IDI_WARNING ) };
    HBITMAP bitmap;
    HRGN region;
    int i;

    /* (at most 65,536 GDI objects, two or four went with every new icon) */
    for (i = 0; i < 40000; i++) SendMessageA( hwnd, WM_SETICON, ICON_BIG, (LPARAM)icon[i & 1] );
    bitmap = CreateBitmap( 4, 4, 1, 32, NULL );
    region = CreateRectRgn( 0, 0, 1, 1 );
    check( "GDI objects are left after 40,000 window icons", bitmap && region );
    DeleteObject( bitmap );
    DeleteObject( region );
    DestroyWindow( hwnd );
}

static void test_wave(void)
{
    WAVEFORMATEX format = { WAVE_FORMAT_PCM, 2, 44100, 176400, 4, 16, 0 };
    HWAVEOUT wave = (HWAVEOUT)0xdead;
    MMRESULT (WINAPI *open)( HWAVEOUT *, UINT, const WAVEFORMATEX *, DWORD_PTR, DWORD_PTR, DWORD ) =
        proc( "winmm.dll", "waveOutOpen" );

    if (!open( &wave, 100, &format, 0, 0, CALLBACK_NULL )) return;
    check( "waveOutOpen writes a null handle when it fails", !wave );
}

static DWORD WINAPI flatten( void *arg )
{
    int (WINAPI *startup)( ULONG_PTR *, const void *, void * ) = proc( "gdiplus.dll", "GdiplusStartup" );
    int (WINAPI *create)( int, void ** ) = proc( "gdiplus.dll", "GdipCreatePath" );
    int (WINAPI *add)( void *, float, float, float, float, float, float, float, float ) =
        proc( "gdiplus.dll", "GdipAddPathBezier" );
    int (WINAPI *flat)( void *, void *, float ) = proc( "gdiplus.dll", "GdipFlattenPath" );
    struct { UINT version; void *callback; BOOL no_thread, no_codecs; } input = { 1 };
    ULONG_PTR token;
    void *path;

    if (startup( &token, &input, NULL ) || create( 0, &path )) return 1;
    add( path, 1e7f, 1e7f, 1e7f + 3, 1e7f + 40, 1e7f + 70, 1e7f - 30, 1e7f + 100, 1e7f );
    return flat( path, NULL, 0.25f );
}

static void test_gdiplus(void)
{
    DWORD ret = 1;
    check( "GdipFlattenPath of a far-away curve ends", ends( flatten, NULL, 10000, &ret ) && !ret );
}

static void test_d3dx11(void)
{
    struct { UINT width, height, depth, array, mips, misc; int format, dimension, file; } info = { 0 };
    LONG (WINAPI *get_info)( const WCHAR *, void *, void *, LONG * ) = proc( "d3dx11_43.dll", "D3DX11GetImageInfoFromFileW" );
    LONG (WINAPI *view)( void *, const WCHAR *, void *, void *, void **, LONG * ) =
        proc( "d3dx11_43.dll", "D3DX11CreateShaderResourceViewFromFileW" );
    PFN_D3D11_CREATE_DEVICE create = proc( "d3d11.dll", "D3D11CreateDevice" );
    ID3D11ShaderResourceView *srv = NULL;
    ID3D11Device *device;
    BITMAPFILEHEADER head = { 0x4d42, 54 + 16 * 8 * 4, 0, 0, 54 };
    BITMAPINFOHEADER bmp = { 40, 16, 8, 1, 32 };
    WCHAR temp[MAX_PATH], file[MAX_PATH + 32];
    BYTE bits[16 * 8 * 4] = { 0 };
    DWORD written;
    HANDLE h;
    LONG hr, hr2 = 1;

    GetTempPathW( MAX_PATH, temp );
    swprintf( file, MAX_PATH + 32, L"%lswfix.bmp", temp );
    h = CreateFileW( file, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL );
    WriteFile( h, &head, sizeof(head), &written, NULL );
    WriteFile( h, &bmp, sizeof(bmp), &written, NULL );
    WriteFile( h, bits, sizeof(bits), &written, NULL );
    CloseHandle( h );

    hr = get_info( file, NULL, &info, &hr2 );
    check( "D3DX11GetImageInfoFromFile", !hr && !hr2 && info.width == 16 && info.height == 8 );
    check( "D3DX11CreateShaderResourceViewFromFile without a device",
           view && view( NULL, file, NULL, NULL, NULL, NULL ) == E_INVALIDARG );
    if (view && create && !create( NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &device, NULL, NULL ))
    {
        D3D11_SHADER_RESOURCE_VIEW_DESC desc = { 0 };
        hr = view( device, file, NULL, NULL, (void **)&srv, &hr2 );
        if (!hr) ID3D11ShaderResourceView_GetDesc( srv, &desc );
        check( "D3DX11CreateShaderResourceViewFromFile", !hr && !hr2 && desc.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D
               && desc.Texture2D.MipLevels == 5 );
        if (!hr) ID3D11ShaderResourceView_Release( srv );
        ID3D11Device_Release( device );
    }
    else printf( "skip D3DX11CreateShaderResourceViewFromFile: no Direct3D 11 device\n" );
    DeleteFileW( file );
}

static void measure(void)
{
    DWORD (WINAPI *state)( DWORD, void * ) = proc( "xinput1_4.dll", "XInputGetState" );
    BYTE buffer[64];
    double start;
    UINT size, i, j;

    start = seconds();
    for (i = 0; i < 1000000; i++) time( NULL );
    printf( "time %.0f ns  time()\n", (seconds() - start) * 1000 );

    start = seconds();
    for (i = 0; i < 300; i++)
    {
        size = 0;
        GetRawInputDeviceInfoW( (HANDLE)0x12345, RIDI_DEVICEINFO, NULL, &size );
    }
    printf( "time %.0f us  GetRawInputDeviceInfo of an unknown device\n", (seconds() - start) / 300 * 1e6 );

    for (j = 0; j < 4; j++) state( j, buffer );
    start = seconds();
    for (i = 0; i < 300; i++) for (j = 0; j < 4; j++) state( j, buffer );
    printf( "time %.0f us  XInputGetState of four empty slots\n", (seconds() - start) / 300 * 1e6 );
}

static const struct { const char *name; void (*func)(void); } tests[] =
{
    { "exports", test_exports }, { "strings", test_strings }, { "files", test_files },
    { "property", test_property }, { "wave", test_wave }, { "gdiplus", test_gdiplus },
    { "d3dx11", test_d3dx11 },
    { "measure", measure }, { "icon", test_icon },
};

int main( int argc, char **argv )
{
    int i;

    for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++)
        if (argc < 2 || !strcmp( argv[1], tests[i].name )) tests[i].func();
    printf( "%d failed\n", failures );
    return failures;
}
