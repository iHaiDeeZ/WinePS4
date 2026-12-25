/* gdi.c: a program that draws with GDI alone, for measuring its way to the desktop.
 *   gdi fps <w> <h> <secs>     whole pictures with SetDIBitsToDevice as fast as they go: how many, and what one costs
 *   gdi mix <w> <h> <count>    changes of all sizes and places (the same ones each run), then waits: the desktop's
 *                              picture of the window must be the same however it was sent
 *   gdi grow <w> <h> <count>   as mix, in <count> windows one after the other, each a little larger than the last (the
 *                              driver's shared memory is made anew on the way)
 *   gdi threads <w> <h> <count>  as mix, in five windows of five threads at once
 * Build: x86_64-w64-mingw32-gcc -O2 -o gdi.exe gdi.c -lgdi32 -luser32 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>

static unsigned int seed = 12345;
static unsigned int rnd( unsigned int *seed, unsigned int n ) { *seed = *seed * 1103515245 + 12345; return (*seed >> 8) % n; }

static double cpu(void)
{
    FILETIME c, x, k, u;
    GetProcessTimes( GetCurrentProcess(), &c, &x, &k, &u );
    return (k.dwLowDateTime + (double)u.dwLowDateTime) / 1e7;
}

static void pump(void)
{
    MSG msg;
    while (PeekMessageA( &msg, 0, 0, 0, PM_REMOVE )) DispatchMessageA( &msg );
}

static void change( HDC dc, int w, int h, BITMAPINFO *info, unsigned int *bits, unsigned int *seed )
{
    int cw = 1 + rnd( seed, rnd( seed, 3 ) ? w / 4 : w ), ch = 1 + rnd( seed, rnd( seed, 3 ) ? h / 4 : h );
    int x = rnd( seed, w - cw + 1 ), y = rnd( seed, h - ch + 1 );
    if (!rnd( seed, 8 )) x = y = 0, cw = w, ch = h;
    SetDIBitsToDevice( dc, x, y, cw, ch, rnd( seed, w ) / 2, 0, 0, h, bits, info, DIB_RGB_COLORS );
    GdiFlush();
    pump();
}

static struct { int w, h, n; BITMAPINFO info; unsigned int *bits; } job;
static volatile LONG done;

static DWORD WINAPI drawer( void *arg )
{
    int id = (int)(INT_PTR)arg, w = job.w * (id + 1) / 5, h = job.h * (id + 1) / 5, i;
    unsigned int own = 77 + id;
    char name[16];
    HDC dc;

    sprintf( name, "mix %d", id );
    dc = GetDC( CreateWindowA( "static", name, WS_POPUP | WS_VISIBLE, id * 10, id * 10, w, h, 0, 0, 0, 0 ) );
    pump();
    for (i = 0; i < job.n; i++) change( dc, w, h, &job.info, job.bits, &own );
    InterlockedIncrement( &done );
    for (;;) { pump(); Sleep( 50 ); }
    return 0;
}

int main( int argc, char **argv )
{
    int mix = !strcmp( argv[1], "mix" ), w = atoi( argv[2] ), h = atoi( argv[3] ), n = atoi( argv[4] ), i;
    int grow = !strcmp( argv[1], "grow" );
    BITMAPINFO info = { { sizeof(info.bmiHeader), w, -h, 1, 32, BI_RGB } };
    HWND win = CreateWindowA( "static", mix ? "mix" : "fps", WS_POPUP | WS_VISIBLE, 0, 0, grow ? w / n : w, grow ? h / n : h, 0, 0, 0, 0 );
    HDC dc = GetDC( win );
    unsigned int *bits = malloc( w * h * 4 );
    LARGE_INTEGER f, a, b;
    double c0;

    for (i = 0; i < w * h; i++) bits[i] = i * 2654435761u;
    pump();
    QueryPerformanceFrequency( &f );
    QueryPerformanceCounter( &a );
    c0 = cpu();
    if (!strcmp( argv[1], "threads" ))
    {
        job.w = w, job.h = h, job.n = n, job.info = info, job.bits = bits;
        for (i = 0; i < 5; i++) CloseHandle( CreateThread( NULL, 0, drawer, (void *)(INT_PTR)i, 0, NULL ) );
        while (done < 5) { pump(); Sleep( 20 ); }
        mix = 1, n = 0;
    }
    if (grow)
    {
        for (i = 1; i <= n; i++)
        {
            char name[16];
            int k, gw = w * i / n, gh = h * i / n;
            sprintf( name, "mix %d", i );
            win = CreateWindowA( "static", name, WS_POPUP | WS_VISIBLE, 0, 0, gw, gh, 0, 0, 0, 0 );
            dc = GetDC( win );
            for (k = 0; k < 5; k++) change( dc, gw, gh, &info, bits, &seed );
        }
        mix = 1, n = 0;
    }
    if (mix)
    {
        for (i = 0; i < n; i++)
        {
            change( dc, w, h, &info, bits, &seed );
        }
        printf( "mix: %d changes sent\n", n );
        fflush( stdout );
        for (;;) { pump(); Sleep( 50 ); }
    }
    for (i = 0;; i++)
    {
        bits[(i * 7) % (w * h)] = i;
        SetDIBitsToDevice( dc, 0, 0, w, h, 0, 0, 0, h, bits, &info, DIB_RGB_COLORS );
        GdiFlush();
        pump();
        QueryPerformanceCounter( &b );
        if (b.QuadPart - a.QuadPart > n * f.QuadPart) break;
    }
    printf( "%dx%d with GDI: %.1f pictures a second, %.2f ms each, %.2f ms of CPU each\n", w, h, (double)i / n, n * 1000.0 / i, (cpu() - c0) * 1000 / i );
    return 0;
}
