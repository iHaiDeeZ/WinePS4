/* (v01.57, #49) A full-screen program as games make one, to see that a lower display mode fills the screen. Build:
 *     x86_64-w64-mingw32-gcc -O1 -o display-modes.exe display-modes.c -lgdi32 -luser32 -lopengl32
 * display-modes.exe <gdi|gl|d3d9|gdiw|glw|d3d9w> <width> <height> [change|no] [seconds]    (w: in a window)
 * change: ChangeDisplaySettings first (gdi, gl), as Unreal Tournament's OpenGL and software drivers do.
 * Draws a red frame at the edge and a blue square at the top left; prints the modes it is offered. */
#include <windows.h>
#include <GL/gl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <d3d9.h>

static LRESULT CALLBACK proc( HWND hwnd, UINT msg, WPARAM wp, LPARAM lp )
{
    if (msg == WM_LBUTTONDOWN) { printf( "click %d %d\n", (short)LOWORD( lp ), (short)HIWORD( lp ) ); fflush( stdout ); }
    if (msg == WM_DISPLAYCHANGE) printf( "WM_DISPLAYCHANGE %d x %d\n", LOWORD( lp ), HIWORD( lp ) );
    if (msg == WM_DESTROY) PostQuitMessage( 0 );
    return DefWindowProcA( hwnd, msg, wp, lp );
}

static void pump( void )
{
    MSG msg;
    while (PeekMessageA( &msg, 0, 0, 0, PM_REMOVE )) { TranslateMessage( &msg ); DispatchMessageA( &msg ); }
}

static void gdi_draw( HDC dc, int w, int h )
{
    RECT r = { 0, 0, w, h };
    HBRUSH red = CreateSolidBrush( RGB( 255, 0, 0 ) ), grey = CreateSolidBrush( RGB( 128, 128, 128 ) );
    HBRUSH blue = CreateSolidBrush( RGB( 0, 0, 255 ) );
    FillRect( dc, &r, red );
    InflateRect( &r, -8, -8 );
    FillRect( dc, &r, grey );
    SetRect( &r, 8, 8, 72, 72 );
    FillRect( dc, &r, blue );
    DeleteObject( red ); DeleteObject( grey ); DeleteObject( blue );
}

int main( int argc, char **argv )
{
    const char *kind = argv[1];
    int w = atoi( argv[2] ), h = atoi( argv[3] ), change = argc > 4 && !strcmp( argv[4], "change" );
    int seconds = argc > 5 ? atoi( argv[5] ) : 5, i;
    DEVMODEA mode = { .dmSize = sizeof(mode) };
    WNDCLASSA cls = { .lpfnWndProc = proc, .hInstance = GetModuleHandleA( 0 ), .lpszClassName = "modes",
                      .hCursor = LoadCursorA( 0, (char *)IDC_ARROW ) };
    HWND hwnd;
    HDC dc;
    DWORD start;
    RECT r;

    setvbuf( stdout, NULL, _IONBF, 0 );
    printf( "modes:" );
    for (i = 0; EnumDisplaySettingsA( NULL, i, &mode ); i++)
        if (mode.dmBitsPerPel == 32) printf( " %lux%lu@%lu", mode.dmPelsWidth, mode.dmPelsHeight, mode.dmDisplayFrequency );
    printf( "\n" );
    RegisterClassA( &cls );
    if (change)
    {
        memset( &mode, 0, sizeof(mode) );
        mode.dmSize = sizeof(mode);
        mode.dmPelsWidth = w;
        mode.dmPelsHeight = h;
        mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
        printf( "ChangeDisplaySettings: %ld\n", ChangeDisplaySettingsA( &mode, CDS_FULLSCREEN ) );
    }
    printf( "screen %d x %d\n", GetSystemMetrics( SM_CXSCREEN ), GetSystemMetrics( SM_CYSCREEN ) );
    hwnd = CreateWindowExA( 0, "modes", "modes", (strstr( kind, "w" ) ? WS_OVERLAPPEDWINDOW : WS_POPUP) | WS_VISIBLE,
                            strstr( kind, "w" ) ? 100 : 0, strstr( kind, "w" ) ? 100 : 0, w, h, 0, 0, cls.hInstance, 0 );
    SetForegroundWindow( hwnd );
    pump();
    start = GetTickCount();
    if (!strncmp( kind, "gdi", 3 ))
    {
        while (GetTickCount() - start < (DWORD)seconds * 1000)
        {
            dc = GetDC( hwnd );
            GetClientRect( hwnd, &r );
            gdi_draw( dc, r.right, r.bottom );
            ReleaseDC( hwnd, dc );
            pump();
            Sleep( 100 );
        }
    }
    else if (!strncmp( kind, "gl", 2 ))
    {
        PIXELFORMATDESCRIPTOR pfd = { sizeof(pfd), 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER, PFD_TYPE_RGBA, 32 };
        HGLRC rc;
        dc = GetDC( hwnd );
        printf( "SetPixelFormat %d\n", SetPixelFormat( dc, ChoosePixelFormat( dc, &pfd ), &pfd ) );
        rc = wglCreateContext( dc );
        wglMakeCurrent( dc, rc );
        printf( "GL %s\n", (const char *)glGetString( GL_RENDERER ) );
        while (GetTickCount() - start < (DWORD)seconds * 1000)
        {
            glViewport( 0, 0, w, h );
            glDisable( GL_SCISSOR_TEST );
            glClearColor( 1, 0, 0, 1 );
            glClear( GL_COLOR_BUFFER_BIT );
            glEnable( GL_SCISSOR_TEST );
            glScissor( 8, 8, w - 16, h - 16 );
            glClearColor( 0.5f, 0.5f, 0.5f, 1 );
            glClear( GL_COLOR_BUFFER_BIT );
            glScissor( 8, h - 72, 64, 64 );
            glClearColor( 0, 0, 1, 1 );
            glClear( GL_COLOR_BUFFER_BIT );
            SwapBuffers( dc );
            pump();
            Sleep( 30 );
        }
    }
    else
    {
        IDirect3D9 *(WINAPI *create)( UINT ) = (void *)GetProcAddress( LoadLibraryA( "d3d9.dll" ), "Direct3DCreate9" );
        IDirect3D9 *d3d = create( D3D_SDK_VERSION );
        IDirect3DDevice9 *dev = NULL;
        D3DPRESENT_PARAMETERS pp = { 0 };
        HRESULT hr;
        pp.BackBufferWidth = w;
        pp.BackBufferHeight = h;
        pp.BackBufferFormat = D3DFMT_X8R8G8B8;
        pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
        pp.hDeviceWindow = hwnd;
        pp.Windowed = !!strstr( kind, "w" );
        pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
        hr = IDirect3D9_CreateDevice( d3d, 0, D3DDEVTYPE_HAL, hwnd, D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp, &dev );
        GetWindowRect( hwnd, &r );
        printf( "CreateDevice %#lx, window %ld,%ld-%ld,%ld, screen %d x %d\n", hr, r.left, r.top, r.right, r.bottom,
                GetSystemMetrics( SM_CXSCREEN ), GetSystemMetrics( SM_CYSCREEN ) );
        while (dev && GetTickCount() - start < (DWORD)seconds * 1000)
        {
            D3DRECT in = { 8, 8, w - 8, h - 8 }, box = { 8, 8, 72, 72 };
            IDirect3DDevice9_Clear( dev, 0, NULL, D3DCLEAR_TARGET, 0xffff0000, 1, 0 );
            IDirect3DDevice9_Clear( dev, 1, &in, D3DCLEAR_TARGET, 0xff808080, 1, 0 );
            IDirect3DDevice9_Clear( dev, 1, &box, D3DCLEAR_TARGET, 0xff0000ff, 1, 0 );
            hr = IDirect3DDevice9_Present( dev, NULL, NULL, NULL, NULL );
            pump();
            Sleep( 30 );
        }
        printf( "last Present %#lx\n", hr );
    }
    return 0;
}
