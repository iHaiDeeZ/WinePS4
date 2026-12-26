/* Windows test (v01.62): is the window that is brought to the front the one that gets a click? With a display driver
 * that leaves the order to nobody (Wine's null driver: HKCU\Software\Wine\Drivers, Graphics=null) it isn't until
 * SetWindowPos( HWND_TOP ), which wineps4.drv's ActivateWindow does; a dialog stays over its owner.
 * x86_64-w64-mingw32-gcc -O1 -Wall tests/zorder.c -o zorder.exe -luser32 && wine zorder.exe */
#include <windows.h>
#include <stdio.h>

static HWND make( const char *name, HWND owner, DWORD style )
{
    HWND h = CreateWindowExA( 0, "zorder", name, style | WS_VISIBLE, 100, 100, 300, 200, owner, 0, 0, 0 );
    ShowWindow( h, SW_SHOW );
    return h;
}
/* the first in the server's list there: what its shallow_window_from_point takes for a click */
static const char *at( void )
{
    static char name[32];
    POINT pt = { 200, 200 };
    RECT r;
    HWND h;

    for (h = GetTopWindow( 0 ); h; h = GetWindow( h, GW_HWNDNEXT ))
        if (IsWindowVisible( h ) && !IsIconic( h ) && GetWindowRect( h, &r ) && PtInRect( &r, pt )) break;
    strcpy( name, "nothing" );
    if (h) GetWindowTextA( h, name, sizeof(name) );
    return name;
}
int main( void )
{
    WNDCLASSA c = { 0, DefWindowProcA, 0, 0, 0, 0, 0, 0, 0, "zorder" };
    HWND game, steam, dialog;
    MSG msg;
    int bad = 0;

    RegisterClassA( &c );
    game = make( "game", 0, WS_OVERLAPPEDWINDOW );
    dialog = make( "dialog", game, WS_POPUP | WS_CAPTION );
    steam = make( "steam", 0, WS_OVERLAPPEDWINDOW );
    while (PeekMessageA( &msg, 0, 0, 0, PM_REMOVE )) DispatchMessageA( &msg );
    printf( "shown last: steam; a click goes to %s\n", at() );
    SetForegroundWindow( game );
    printf( "the game brought to the front (active: %s); a click goes to %s\n",
            GetForegroundWindow() == game ? "game" : "another", at() );
    SetWindowPos( game, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE );
    printf( "with SetWindowPos: a click goes to %s\n", at() );
    bad |= strcmp( at(), "dialog" ) != 0;
    ShowWindow( dialog, SW_HIDE );
    printf( "its dialog hidden: %s\n", at() );
    bad |= strcmp( at(), "game" ) != 0;
    SetWindowPos( game, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE );
    printf( "sent to the back: %s\n", at() );
    bad |= strcmp( at(), "steam" ) != 0;
    ShowWindow( steam, SW_MINIMIZE );
    printf( "steam minimized: %s\n", at() );
    bad |= strcmp( at(), "game" ) != 0;
    printf( bad ? "FAILED\n" : "ok\n" );
    return bad;
}
