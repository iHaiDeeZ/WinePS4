/* Host test of the thread alerts of Wine's Unix side (NtAlertThreadByThreadId, NtWaitForAlertByThreadId in
 * dlls/ntdll/unix/sync.c; v01.57), which critical sections, SRW locks and condition variables sleep on: pairs of
 * threads wake each other while the program closes handles of its own a second time, as some games do. With the
 * alerts on events (as before v01.57: WINEPS4_ALERT_FUTEX=0) such a close takes a thread's event away and it
 * stands for good; on a word of memory nothing can. Then the timeouts. The functions are taken from the source,
 * the events are the fast waits' own (port/ps4_ntsync.c) behind a small handle table. From the repository root:
 * W=$HOME/wine-ps4-build/src/wine; sed -n '/^union tid_alert_entry$/,$p' $W/dlls/ntdll/unix/sync.c |
 *     awk '{print} /^NTSTATUS WINAPI NtWaitForAlertByThreadId/{f=1} f&&/^}/{exit}' > /tmp/alert-source.h
 * clang -O2 -g -Iport/include -I$W/include -DSOURCE='"/tmp/alert-source.h"' tests/alert.c -o /tmp/wineps4-alert \
 *     -lpthread && /tmp/wineps4-alert && WINEPS4_ALERT_FUTEX=0 /tmp/wineps4-alert (stands still) */
#define main fastsync_main
#include "fastsync.c"
#undef main

#define __PS4_WINE__
#define WINAPI
#define DECLSPEC_ALIGN(x)
#define FALSE 0
#define TRUE 1
#define TICKSPERSEC 10000000
#define TIMEOUT_INFINITE (((LONGLONG)0x80000000) << 32)
#define STATUS_SUCCESS 0
#define STATUS_ALERTED 0x101
#define STATUS_TIMEOUT 0x102
#define STATUS_INVALID_CID 0xC000000B
#define STATUS_INVALID_HANDLE 0xC0000008
#define EVENT_ALL_ACCESS 0
#define SynchronizationEvent 1
#define TRACE( ... ) do {} while (0)
#define FIXME( ... ) do {} while (0)
#define ARRAY_SIZE( a ) (sizeof(a) / sizeof((a)[0]))
#define InterlockedExchange( p, v ) __atomic_exchange_n( p, v, __ATOMIC_SEQ_CST )
#define InterlockedCompareExchangePointer( p, v, c ) __sync_val_compare_and_swap( p, c, v )
typedef int LONG, BOOL;
typedef long long LONGLONG;
typedef unsigned long long ULONGLONG;
typedef unsigned int ULONG, NTSTATUS;
typedef unsigned long ULONG_PTR;
typedef void *HANDLE;
typedef union { LONGLONG QuadPart; } LARGE_INTEGER;
static __thread struct teb { struct { HANDLE UniqueThread; } ClientId; } teb;
static struct teb *NtCurrentTeb( void ) { return &teb; }
static unsigned int wine_server_obj_handle( HANDLE h ) { return (unsigned int)(ULONG_PTR)h; }
static void *anon_mmap_alloc( size_t size, int prot ) { return mmap( NULL, size, prot, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0 ); }

/* a handle table: the lowest free handle is the next one given out, as wineserver does */
static pthread_mutex_t handles_lock = PTHREAD_MUTEX_INITIALIZER;
static int handles[4096];
static NTSTATUS NtCreateEvent( HANDLE *h, unsigned int access, void *attr, int type, int signaled )
{
    unsigned int i;
    pthread_mutex_lock( &handles_lock );
    for (i = 1; handles[i]; i++) ;
    handles[i] = event( type != SynchronizationEvent, signaled );
    *h = (HANDLE)(ULONG_PTR)(i * 4);
    pthread_mutex_unlock( &handles_lock );
    return 0;
}
static NTSTATUS NtClose( HANDLE h )
{
    const unsigned int i = (ULONG_PTR)h / 4;
    pthread_mutex_lock( &handles_lock );
    if (handles[i]) ps4ns_destroy( handles[i] );
    handles[i] = 0;
    pthread_mutex_unlock( &handles_lock );
    return 0;
}
static NTSTATUS NtQueryPerformanceCounter( LARGE_INTEGER *c, LARGE_INTEGER *f ) { c->QuadPart = ns_now( 0 ) / 100; return 0; }
static NTSTATUS NtQuerySystemTime( LARGE_INTEGER *t ) { t->QuadPart = ns_now( 1 ) / 100; return 0; }
static NTSTATUS NtSetEvent( HANDLE h, LONG *prev ) { return set( handles[(ULONG_PTR)h / 4] ) ? STATUS_INVALID_HANDLE : 0; }
static NTSTATUS NtWaitForSingleObject( HANDLE h, BOOL alertable, const LARGE_INTEGER *timeout )
{
    const int id = handles[(ULONG_PTR)h / 4];
    const int ms = !timeout || timeout->QuadPart == TIMEOUT_INFINITE ? -1 : (int)(-timeout->QuadPart / 10000);
    const int ret = wait_for( &id, 1, 0, (ULONG_PTR)NtCurrentTeb()->ClientId.UniqueThread, ms );
    return !ret ? 0 : ret == -ETIMEDOUT ? STATUS_TIMEOUT : STATUS_INVALID_HANDLE;
}
static const char *debugstr_timeout( const LARGE_INTEGER *t ) { return ""; }

NTSTATUS WINAPI NtAlertThreadByThreadId( HANDLE tid );
#include SOURCE

enum { PLAYERS = 72 };
static volatile unsigned int turns[PLAYERS];
static volatile int stop;
static HANDLE tid_of( unsigned int n ) { return (HANDLE)(ULONG_PTR)(0x20 + 4 * n); }

/* as RtlWaitOnAddress' callers do: it looks at its word again after each wake-up */
static volatile int ball[PLAYERS / 2];
static void *player( void *arg )
{
    const unsigned int n = (ULONG_PTR)arg;
    NtCurrentTeb()->ClientId.UniqueThread = tid_of( n );
    while (!stop)
    {
        while (__atomic_load_n( &ball[n / 2], __ATOMIC_SEQ_CST ) != (int)(n & 1) && !stop)
        {
            NTSTATUS status = NtWaitForAlertByThreadId( NULL, NULL );
            check( status == STATUS_ALERTED || status == STATUS_INVALID_HANDLE );
            if (status == STATUS_INVALID_HANDLE) usleep( 100 );
        }
        turns[n]++;
        __atomic_store_n( &ball[n / 2], !(n & 1), __ATOMIC_SEQ_CST );
        NtAlertThreadByThreadId( tid_of( n ^ 1 ) );
    }
    return NULL;
}

/* opens a few handles, closes them, and closes them once more a little later */
static void *closes_twice( void *arg )
{
    HANDLE h[8];
    unsigned int i;
    while (!stop)
    {
        for (i = 0; i < 8; i++) NtCreateEvent( &h[i], 0, NULL, 0, 0 );
        usleep( 50 );
        for (i = 0; i < 8; i++) NtClose( h[i] );
        usleep( 50 );
        for (i = 0; i < 8; i++) NtClose( h[i] );
    }
    return NULL;
}

int main( int argc, char **argv )
{
    pthread_t threads[8], closer;
    LARGE_INTEGER timeout;
    unsigned int i, last;
    uint64_t t;

    setvbuf( stdout, NULL, _IONBF, 0 );
    signal( SIGALRM, too_long );
    part = "alert";
    check( ps4ns_device_fd() >= 0 );
    alarm( 40 );

    NtCurrentTeb()->ClientId.UniqueThread = tid_of( 100 );
    timeout.QuadPart = -500000;  /* 50 ms */
    t = ns_now( 0 );
    check( NtWaitForAlertByThreadId( NULL, &timeout ) == STATUS_TIMEOUT );
    t = (ns_now( 0 ) - t) / 1000000;
    check( t >= 49 && t < 150 );
    NtAlertThreadByThreadId( tid_of( 100 ) );
    NtAlertThreadByThreadId( tid_of( 100 ) );
    check( NtWaitForAlertByThreadId( NULL, NULL ) == STATUS_ALERTED );
    timeout.QuadPart = 0;
    check( NtWaitForAlertByThreadId( NULL, &timeout ) == STATUS_TIMEOUT );
    NtAlertThreadByThreadId( tid_of( 100 ) );
    check( NtWaitForAlertByThreadId( NULL, &timeout ) == STATUS_ALERTED );

    for (i = 0; i < 8; i++) pthread_create( &threads[i], NULL, player, (void *)(ULONG_PTR)i );
    t = ns_now( 0 );
    last = turns[0];
    sleep( 2 );
    printf( "alert: %u turns of a pair in %.1f s\n", turns[0] - last, (ns_now( 0 ) - t) / 1e9 );
    stop = 1;
    for (i = 0; i < 8; i++) NtAlertThreadByThreadId( tid_of( i ) );
    for (i = 0; i < 8; i++) pthread_join( threads[i], NULL );

    /* threads that first wait while the program is at it */
    stop = 0;
    pthread_create( &closer, NULL, closes_twice, NULL );
    for (i = 8; i < PLAYERS; i++)
    {
        usleep( 300 );
        pthread_create( &threads[0], NULL, player, (void *)(ULONG_PTR)i );
    }
    sleep( 2 );
    for (i = 8; i < PLAYERS; i += 2)
    {
        last = turns[i];
        alarm( 10 );
        while (turns[i] < last + 100) usleep( 1000 );
    }
    printf( "alert: a program that closes its handles twice goes on\n" );
    _exit( 0 );
}
