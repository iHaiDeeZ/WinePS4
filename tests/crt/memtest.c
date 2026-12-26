/*
 * (v01.58) memcpy, memmove, memset and memcmp of the C runtimes and ntdll.dll (include/wine/ps4_fastmem.h in the
 * Wine tree), as programs get them: from the DLL. Random sizes, places and overlaps, right up to pages without
 * access, against a loop of bytes; then what a call takes.
 *
 *   x86_64-w64-mingw32-gcc -O2 -fno-builtin -o memtest.exe tests/crt/memtest.c     (and i686-w64-mingw32-gcc)
 *   wine memtest.exe [dll] [rounds]          WINEPS4_FAST_COPY=0: the functions as before v01.58
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>

typedef unsigned char byte;
static void *(__cdecl *p_memcpy)( void *, const void *, size_t );
static void *(__cdecl *p_memmove)( void *, const void *, size_t );
static void *(__cdecl *p_memset)( void *, int, size_t );
static int (__cdecl *p_memcmp)( const void *, const void *, size_t );

static unsigned int rnd( void )
{
    static unsigned long long x = 88172645463325252ull;
    x ^= x << 13; x ^= x >> 7; x ^= x << 17;
    return (unsigned int)(x >> 16);
}
static unsigned long long tsc( void ) { unsigned int a, d; __asm__ volatile( "rdtsc" : "=a" (a), "=d" (d) ); return (unsigned long long)d << 32 | a; }

enum { A = 0x4000 };
static byte shadow[A], tmp[A];

static void move_bytes( volatile byte *d, const byte *s, size_t n )
{
    size_t i;
    for (i = 0; i < n; i++) ((volatile byte *)tmp)[i] = s[i];
    for (i = 0; i < n; i++) d[i] = tmp[i];
}
static size_t differs( const byte *a, const byte *b, size_t lo, size_t hi )
{
    for (; lo < hi; lo++) if (a[lo] != b[lo]) return lo;
    return ~(size_t)0;
}

static int check( unsigned int rounds )
{
    byte *m = VirtualAlloc( NULL, 0x40000, MEM_RESERVE, PAGE_NOACCESS ), *p = m + 0x1000, *q = m + 0x20000;
    unsigned int i, bad = 0;
    size_t k;

    VirtualAlloc( p, A, MEM_COMMIT, PAGE_READWRITE );
    VirtualAlloc( q, A, MEM_COMMIT, PAGE_READWRITE );
    for (k = 0; k < A; k++) p[k] = shadow[k] = rnd(), q[k] = rnd();
    for (i = 0; i < rounds && bad < 10; i++)
    {
        const size_t n = rnd() % (i % 16 == 0 ? 5000 : i % 4 == 0 ? 300 : 70), room = A - n;
        size_t d = i & 1 ? rnd() % (room + 1) : i & 2 ? 0 : room, s = rnd() % 3 ? rnd() % (room + 1) : i & 4 ? 0 : room;
        size_t lo, hi;
        void *ret;
        int x, y;

        switch (rnd() % 4)
        {
        case 0:  /* overlapping, near each other */
            s = d + rnd() % 200 < room ? d + rnd() % 100 : d > 100 ? d - rnd() % 100 : 0;
            if (s > room) s = room;
            /* fall through */
        case 1:
            ret = (i & 8 ? p_memmove : p_memcpy)( p + d, p + s, n );
            move_bytes( shadow + d, shadow + s, n );
            break;
        case 2:
            ret = (i & 8 ? p_memmove : p_memcpy)( p + d, q + s, n );
            move_bytes( shadow + d, q + s, n );
            break;
        default:
            x = rnd();
            ret = p_memset( p + d, x, n );
            for (k = 0; k < n; k++) ((volatile byte *)shadow)[d + k] = x;
            break;
        }
        lo = d > 64 ? d - 64 : 0; hi = d + n + 64 < A ? d + n + 64 : A;
        if (i % 1024 == 0) lo = 0, hi = A;
        if (ret != p + d || (k = differs( p, shadow, lo, hi )) != ~(size_t)0)
        {
            printf( "round %u: %u bytes from %u to %u: wrong\n", i, (unsigned)n, (unsigned)s, (unsigned)d );
            bad++;
        }
        /* the same bytes in the other block, up to two of them changed */
        s = i & 16 ? room : rnd() % (room + 1);
        move_bytes( q + s, p + d, n );
        if (n && i % 4) q[s + rnd() % n] ^= 1 << rnd() % 8;
        if (n && i % 8 == 1) q[s + rnd() % n] ^= 0x80;
        for (k = 0; k < n && p[d + k] == q[s + k]; k++) ;
        y = k == n ? 0 : p[d + k] > q[s + k] ? 1 : -1;
        x = p_memcmp( p + d, q + s, n );
        if ((x > 0) - (x < 0) != y) { printf( "round %u: compare of %u bytes: %d, not %d\n", i, (unsigned)n, x, y ); bad++; }
    }
    printf( "%u rounds, %u wrong\n", i, bad );
    return bad;
}

static void cost( void )
{
    static const unsigned int sizes[] = { 8, 24, 48, 100, 256, 1024, 4096, 16384, 0 };
    static __declspec(align(64)) byte a[32768], b[32768];
    static unsigned int off[1024];
    unsigned int i, j, k;

    memset( a, 1, sizeof(a) ); memset( b, 1, sizeof(b) );
    printf( "cycles a call, random places (best of 300)\n%6s %8s %8s %8s\n", "bytes", "memmove", "memset", "memcmp" );
    for (j = 0; j < ARRAYSIZE(sizes); j++)
    {
        unsigned long long t, best[3] = { ~0ull, ~0ull, ~0ull };
        volatile int sink = 0;

        for (i = 0; i < 1024; i++) off[i] = rnd();
        for (i = 0; i < 300; i++)
        {
#define N (sizes[j] ? sizes[j] : off[k] >> 16 & 127)
            if (!sizes[j]) for (k = 0; k < 1024; k++) off[k] = rnd();
            t = tsc(); for (k = 0; k < 1024; k++) p_memmove( a + (off[k] & 63), b + (off[k] >> 8 & 63), N ); t = tsc() - t; if (t < best[0]) best[0] = t;
            t = tsc(); for (k = 0; k < 1024; k++) p_memset( a + (off[k] & 63), 1, N ); t = tsc() - t; if (t < best[1]) best[1] = t;
            for (k = 0; k < sizeof(a); k++) a[k] = b[k];
            t = tsc(); for (k = 0; k < 1024; k++) sink += p_memcmp( a + (off[k] & 63), b + (off[k] >> 8 & 63), N ); t = tsc() - t; if (t < best[2]) best[2] = t;
        }
        if (sizes[j]) printf( "%6u", sizes[j] ); else printf( " 0-127" );
        printf( " %8.1f %8.1f %8.1f\n", best[0] / 1024.0, best[1] / 1024.0, best[2] / 1024.0 );
    }
}

int main( int argc, char **argv )
{
    const char *name = argc > 1 ? argv[1] : "ucrtbase.dll";
    HMODULE dll = LoadLibraryA( name );

    p_memcpy = (void *)GetProcAddress( dll, "memcpy" );
    p_memmove = (void *)GetProcAddress( dll, "memmove" );
    p_memset = (void *)GetProcAddress( dll, "memset" );
    p_memcmp = (void *)GetProcAddress( dll, "memcmp" );
    if (!p_memcpy || !p_memmove || !p_memset || !p_memcmp) { printf( "%s: no such functions\n", name ); return 2; }
    printf( "%s, %u bits: ", name, (unsigned)sizeof(void *) * 8 );
    if (check( argc > 2 ? atoi( argv[2] ) : 3000000 )) return 1;
    if (argc <= 3) cost();
    return 0;
}
