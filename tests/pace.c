/* pace.c: a D3D11 (or, with "9", D3D9) program that only clears and shows its picture: how evenly the frames come
 * under a frame rate cap (DXVK_CONFIG="dxgi.maxFrameRate=30;d3d9.maxFrameRate=30", DXVK's DLLs beside it), and what each thread of the process uses meanwhile.
 * Build: x86_64-w64-mingw32-gcc -O2 -o pace.exe pace.c -ld3d11 -ldxgi -ldxguid -ld3d9 -luser32 -lm */
#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <d3d9.h>
#include <tlhelp32.h>
#include <math.h>
#include <stdio.h>

#define MAXT 128
static struct { DWORD id; double start, end; WCHAR name[40]; } threads[MAXT];
static int count;

static void read_threads( int last )
{
    HRESULT (WINAPI *describe)( HANDLE, WCHAR ** ) = (void *)GetProcAddress( GetModuleHandleA( "kernelbase" ), "GetThreadDescription" );
    HANDLE snap = CreateToolhelp32Snapshot( TH32CS_SNAPTHREAD, 0 ), h;
    THREADENTRY32 e = { sizeof(e) };
    int i, ok;

    for (ok = Thread32First( snap, &e ); ok; ok = Thread32Next( snap, &e ))
    {
        FILETIME c, x, k, u;
        WCHAR *text = NULL;
        double t;
        if (e.th32OwnerProcessID != GetCurrentProcessId()) continue;
        if (!(h = OpenThread( THREAD_ALL_ACCESS, FALSE, e.th32ThreadID ))) continue;
        GetThreadTimes( h, &c, &x, &k, &u );
        t = ((((ULONGLONG)k.dwHighDateTime + u.dwHighDateTime) << 32) + k.dwLowDateTime + (double)u.dwLowDateTime) / 1e7;
        for (i = 0; i < count && threads[i].id != e.th32ThreadID; i++) ;
        if (i == count) { if (count == MAXT) continue; count++; threads[i].id = e.th32ThreadID; threads[i].start = t; }
        threads[i].end = t;
        if (describe && !describe( h, &text ) && text) lstrcpynW( threads[i].name, text, 40 );
        if (!last) threads[i].start = t;
        CloseHandle( h );
    }
    CloseHandle( snap );
}

int main( int argc, char **argv )
{
    int nine = argc > 1 && argv[1][0] == '9', secs = argc > 2 ? atoi( argv[2] ) : 10, i, n = 0;
    static double t[100000];
    LARGE_INTEGER f, a, b;
    HWND win = CreateWindowA( "static", "pace", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, 640, 480, 0, 0, 0, 0 );
    double sum = 0, dev = 0, lo = 1e9, hi = 0;
    int off = 0;
    IDXGISwapChain *chain = NULL;
    ID3D11Device *dev11 = NULL;
    ID3D11DeviceContext *ctx = NULL;
    ID3D11Texture2D *tex;
    ID3D11RenderTargetView *view = NULL;
    IDirect3DDevice9 *dev9 = NULL;
    HRESULT hr;
    MSG msg;

    if (nine)
    {
        IDirect3D9 *d3d = Direct3DCreate9( D3D_SDK_VERSION );
        D3DPRESENT_PARAMETERS pp = { 640, 480, D3DFMT_X8R8G8B8, 2, 0, 0, D3DSWAPEFFECT_DISCARD, win, TRUE };
        pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
        hr = IDirect3D9_CreateDevice( d3d, 0, D3DDEVTYPE_HAL, win, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &dev9 );
    }
    else
    {
        DXGI_SWAP_CHAIN_DESC desc = { { 640, 480, { 0, 0 }, DXGI_FORMAT_B8G8R8A8_UNORM }, { 1, 0 }, DXGI_USAGE_RENDER_TARGET_OUTPUT, 2, win, TRUE, DXGI_SWAP_EFFECT_DISCARD };
        hr = D3D11CreateDeviceAndSwapChain( NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &desc, &chain, &dev11, NULL, &ctx );
        if (!hr) hr = IDXGISwapChain_GetBuffer( chain, 0, &IID_ID3D11Texture2D, (void **)&tex );
        if (!hr) hr = ID3D11Device_CreateRenderTargetView( dev11, (ID3D11Resource *)tex, NULL, &view );
    }
    if (hr) { printf( "no device: %#lx\n", hr ); return 1; }
    QueryPerformanceFrequency( &f );
    for (i = 0;; i++)
    {
        while (PeekMessageA( &msg, 0, 0, 0, PM_REMOVE )) DispatchMessageA( &msg );
        if (nine)
        {
            IDirect3DDevice9_Clear( dev9, 0, NULL, D3DCLEAR_TARGET, i * 0x010203, 1, 0 );
            IDirect3DDevice9_Present( dev9, NULL, NULL, NULL, NULL );
        }
        else
        {
            float color[4] = { (i & 63) / 63.0f, 0.5f, 0.2f, 1 };
            ID3D11DeviceContext_ClearRenderTargetView( ctx, view, color );
            IDXGISwapChain_Present( chain, 0, 0 );
        }
        QueryPerformanceCounter( &b );
        if (i == 60) { read_threads( 0 ); a = b; }  /* (the first frames load things) */
        if (i < 60) continue;
        if (n < 100000) t[n++] = (double)b.QuadPart / f.QuadPart * 1000;
        if (b.QuadPart - a.QuadPart > secs * f.QuadPart) break;
    }
    read_threads( 1 );
    for (i = 1; i < n; i++)
    {
        double d = t[i] - t[i - 1];
        sum += d;
        if (d < lo) lo = d;
        if (d > hi) hi = d;
    }
    sum /= n - 1;
    for (i = 1; i < n; i++) if (fabs( t[i] - t[i - 1] - sum ) > 1) off++;
    for (i = 1; i < n; i++) dev += (t[i] - t[i - 1] - sum) * (t[i] - t[i - 1] - sum);
    printf( "%d-bit %s: %.3f fps; frames %.2f ms (%.2f to %.2f, deviation %.3f; %d of %d more than 1 ms off)\n", (int)sizeof(void *) * 8, nine ? "D3D9" : "D3D11",
            1000 / sum, sum, lo, hi, sqrt( dev / (n - 1) ), off, n - 1 );
    for (i = 0; i < count; i++)
        if (threads[i].end - threads[i].start > 0.005 * secs)
            printf( "  %-24ls %5.1f%% of a core\n", threads[i].name[0] ? threads[i].name : L"(no name)", (threads[i].end - threads[i].start) * 100 / secs );
    fflush( stdout );
    ExitProcess( 0 );
}
