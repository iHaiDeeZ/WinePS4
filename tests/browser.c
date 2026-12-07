/* WinePS4's browser test (browser.exe, 64-bit): Internet Explorer's WebBrowser control in a plain Win32
 * window, hosted by ATL's AtlAxWin as many programs do, showing a page it writes to %TEMP%. Tests Wine's
 * MSHTML on wine-gecko without .NET. Logs to Z:\data\WinePS4\dotnet-tests.log with the .NET tests: the
 * control, then after 3 s the page's title and ready state. Built by tests/build.sh. */
#define COBJMACROS
#include <windows.h>
#include <exdisp.h>
#include <stdio.h>

static const char page[] =
    "<!DOCTYPE html><html><head><meta charset='utf-8'><meta http-equiv='X-UA-Compatible' content='IE=edge'>"
    "<title>WinePS4 native browser test</title><style>"
    "body{font-family:Arial,sans-serif;margin:0;color:#eef;background:linear-gradient(135deg,#0d3b2e,#1d2a5a)}"
    "h1{margin:0;padding:18px 24px;background:rgba(0,0,0,.35)}p,div{margin:16px 24px;font-size:20px}"
    "#clock{font-size:44px;font-weight:bold;color:#7fffd4}</style></head><body>"
    "<h1>WebBrowser control in a Win32 program</h1>"
    "<p>No .NET here: ATL hosts Internet Explorer's control, Wine's MSHTML draws it with wine-gecko.</p>"
    "<div id='clock'>(script did not run)</div><div id='agent'></div>"
    "<script>function t(){document.getElementById('clock').innerHTML=new Date().toLocaleTimeString();}"
    "document.getElementById('agent').innerHTML=navigator.userAgent+', document mode '+document.documentMode;"
    "t();setInterval(t,500);</script></body></html>";

static HWND browser_window;

static void log_line( const char *fmt, ... )
{
    char line[1024];
    int len;
    va_list args;
    HANDLE file;
    DWORD written;

    len = snprintf( line, sizeof(line), "[browser %d-bit %7.2fs] ", (int)sizeof(void *) * 8, GetTickCount() / 1000.0 );
    va_start( args, fmt );
    len += vsnprintf( line + len, sizeof(line) - len - 2, fmt, args );
    va_end( args );
    if (len > (int)sizeof(line) - 3) len = sizeof(line) - 3;
    line[len++] = '\r';
    line[len++] = '\n';
    fwrite( line, 1, len, stdout );
    file = CreateFileA( "Z:\\data\\WinePS4\\dotnet-tests.log", FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                        NULL, OPEN_ALWAYS, 0, NULL );
    if (file == INVALID_HANDLE_VALUE) return;
    WriteFile( file, line, len, &written, NULL );
    CloseHandle( file );
}

static void report( void )
{
    HRESULT (WINAPI *get_control)( HWND, IUnknown ** );
    IUnknown *control = NULL;
    IWebBrowser2 *web;
    BSTR name = NULL;
    READYSTATE state = 0;

    get_control = (void *)GetProcAddress( GetModuleHandleW( L"atl.dll" ), "AtlAxGetControl" );
    if (!get_control || FAILED(get_control( browser_window, &control )) || !control)
    {
        log_line( "FAIL: no control in the AtlAxWin window" );
        return;
    }
    if (SUCCEEDED(IUnknown_QueryInterface( control, &IID_IWebBrowser2, (void **)&web )))
    {
        IWebBrowser2_get_ReadyState( web, &state );
        IWebBrowser2_get_LocationName( web, &name );
        log_line( "page: \"%ls\", ready state %d (4 = complete)", name ? name : L"", state );
        SysFreeString( name );
        IWebBrowser2_Release( web );
    }
    else log_line( "FAIL: the control is no IWebBrowser2" );
    IUnknown_Release( control );
}

static LRESULT CALLBACK wndproc( HWND hwnd, UINT msg, WPARAM wp, LPARAM lp )
{
    switch (msg)
    {
    case WM_SIZE:
        if (browser_window) MoveWindow( browser_window, 0, 0, LOWORD(lp), HIWORD(lp), TRUE );
        return 0;
    case WM_TIMER:
        KillTimer( hwnd, 1 );
        report();
        return 0;
    case WM_DESTROY:
        log_line( "window closed" );
        PostQuitMessage( 0 );
        return 0;
    }
    return DefWindowProcW( hwnd, msg, wp, lp );
}

int WINAPI wWinMain( HINSTANCE inst, HINSTANCE prev, WCHAR *cmdline, int show )
{
    BOOL (WINAPI *atl_init)( void );
    WCHAR path[MAX_PATH], url[MAX_PATH + 16], *p;
    WNDCLASSW wc = { 0 };
    HANDLE file;
    HMODULE atl;
    DWORD written;
    HWND hwnd;
    MSG m;

    log_line( "---- start ----" );
    CoInitialize( NULL );
    GetTempPathW( MAX_PATH - 32, path );
    lstrcatW( path, L"wineps4-browser-test.html" );
    file = CreateFileW( path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL );
    if (file == INVALID_HANDLE_VALUE)
    {
        log_line( "FAIL: could not write %ls", path );
        return 1;
    }
    WriteFile( file, page, sizeof(page) - 1, &written, NULL );
    CloseHandle( file );
    lstrcpyW( url, L"file:///" );
    lstrcatW( url, path );
    for (p = url; *p; p++) if (*p == '\\') *p = '/';

    if (!(atl = LoadLibraryW( L"atl.dll" )) || !(atl_init = (void *)GetProcAddress( atl, "AtlAxWinInit" )) || !atl_init())
    {
        log_line( "FAIL: ATL's AtlAxWinInit" );
        return 1;
    }
    wc.lpfnWndProc = wndproc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW( NULL, (LPCWSTR)IDC_ARROW );
    wc.lpszClassName = L"WinePS4BrowserTest";
    RegisterClassW( &wc );
    hwnd = CreateWindowW( L"WinePS4BrowserTest", L"Browser test (no .NET)", WS_OVERLAPPEDWINDOW,
                          CW_USEDEFAULT, CW_USEDEFAULT, 1100, 700, NULL, NULL, inst, NULL );
    browser_window = CreateWindowExW( 0, L"AtlAxWin", url, WS_CHILD | WS_VISIBLE, 0, 0, 1100, 700, hwnd, NULL, inst, NULL );
    log_line( "window %p, WebBrowser control window %p, page %ls", hwnd, browser_window, url );
    if (!browser_window) log_line( "FAIL: AtlAxWin did not make the control (error %lu)", GetLastError() );
    ShowWindow( hwnd, show );
    SendMessageW( hwnd, WM_SIZE, 0, MAKELPARAM( 1100, 700 ));
    SetTimer( hwnd, 1, 3000, NULL );
    while (GetMessageW( &m, NULL, 0, 0 ))
    {
        TranslateMessage( &m );
        DispatchMessageW( &m );
    }
    CoUninitialize();
    return 0;
}
