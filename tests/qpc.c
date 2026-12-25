/* qpc.c: what a QueryPerformanceCounter costs, whether it ever goes back (in one thread, and between threads), and how
 * far it is from Wine's own counter (NtQueryPerformanceCounter). Build: x86_64-w64-mingw32-gcc -O2 -o qpc.exe qpc.c */
#include <windows.h>
#include <stdio.h>

typedef LONG (WINAPI *nt_query)( LARGE_INTEGER *, LARGE_INTEGER * );
static volatile LONGLONG last;
static volatile LONG back;
static LONGLONG worst;

static DWORD WINAPI racer( void *arg )
{
    int i;
    for (i = 0; i < 2000000; i++)
    {
        LONGLONG seen = last;
        LARGE_INTEGER c;
        MemoryBarrier();
        QueryPerformanceCounter( &c );
        if (c.QuadPart < seen)
        {
            InterlockedIncrement( &back );
            if (seen - c.QuadPart > worst) worst = seen - c.QuadPart;
        }
        InterlockedCompareExchange64( &last, c.QuadPart, seen );
    }
    return 0;
}

int main(void)
{
    nt_query query = (nt_query)GetProcAddress( GetModuleHandleA( "ntdll" ), "NtQueryPerformanceCounter" );
    LARGE_INTEGER a, b, c, p;
    LONGLONG lo = 0, hi = 0;
    HANDLE h[4];
    int i, k;

    QueryPerformanceCounter( &p );
    query( &a, NULL );
    for (i = 0; i < 5000000; i++) QueryPerformanceCounter( &c );
    query( &b, NULL );
    printf( "QueryPerformanceCounter: %.1f ns a call\n", (b.QuadPart - a.QuadPart) * 100.0 / 5000000 );
    query( &a, NULL );
    for (i = 0; i < 2000000; i++) query( &c, NULL );
    query( &b, NULL );
    printf( "NtQueryPerformanceCounter: %.1f ns a call\n", (b.QuadPart - a.QuadPart) * 100.0 / 2000000 );
    for (k = i = 0; i < 5000000; i++)
    {
        QueryPerformanceCounter( &c );
        if (c.QuadPart < p.QuadPart) k++;
        p = c;
    }
    printf( "went back in one thread: %d of 5000000\n", k );
    for (i = 0; i < 4; i++) h[i] = CreateThread( NULL, 0, racer, NULL, 0, NULL );
    WaitForMultipleObjects( 4, h, TRUE, INFINITE );
    printf( "behind another thread's: %ld of 8000000, at most %d ticks\n", back, (int)worst );
    for (k = 0; k < 30; k++, Sleep( 100 ))
        for (i = 0; i < 20000; i++)
        {
            LONGLONG d = 0;
            query( &a, NULL );
            QueryPerformanceCounter( &c );
            query( &b, NULL );
            if (b.QuadPart - a.QuadPart > 20) continue;
            if (c.QuadPart < a.QuadPart) d = c.QuadPart - a.QuadPart;
            if (c.QuadPart > b.QuadPart) d = c.QuadPart - b.QuadPart;
            if (d < lo) lo = d;
            if (d > hi) hi = d;
        }
    printf( "outside Wine's counter just before and after it: %d to %d ticks of 100 ns over 3 s\n", (int)lo, (int)hi );
    return 0;
}
