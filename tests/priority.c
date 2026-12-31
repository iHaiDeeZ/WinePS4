/* Host test of a thread's priority in Wine's Unix side (dlls/ntdll/unix/thread.c, v01.58): a thread that sets its own
 * priority asks wineserver only the first time through a handle, everyone in the process sees the value, a closed
 * handle's number is not taken for the old thread, and the process's first thread goes first when that is on. The functions are taken
 * from the source; wineserver is a table here. From the repository root:
 * W=$HOME/wine-ps4-build/src/wine; sed -n '/^static TEB \*ps4_main_teb/,/^#endif/p' $W/dlls/ntdll/unix/thread.c |
 *     sed '$d' > /tmp/priority-source.h
 * clang -O2 -g -Wall -DSOURCE='"/tmp/priority-source.h"' tests/priority.c -o /tmp/wineps4-priority -lpthread &&
 *     WINEPS4_MAIN_FIRST=1 /tmp/wineps4-priority && WINEPS4_QUICK_PRIORITY=0 /tmp/wineps4-priority (as before v01.58),
 *     and (v01.62: by itself for a 64-bit game) with nothing set, WINEPS4_MAIN_FIRST=0, WINEPS4_LIGHT_MODE=0, TEST_WOW64=1
 * (v01.65) the last three also with WINEPS4_FIRST_PRIORITY=0: the first thread's own SetThreadPriority without effect */
#include <sched.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TRUE 1
#define FALSE 0
#define STATUS_PENDING 0x103
#define THREAD_PRIORITY_LOWEST -2
#define THREAD_PRIORITY_HIGHEST 2
#define ARRAY_SIZE( a ) (sizeof(a) / sizeof((a)[0]))
#define HandleToULong( h ) ((unsigned int)(unsigned long)(h))
#define GetCurrentThread() ((HANDLE)~1ul)
#define GetCurrentThreadId() HandleToULong( NtCurrentTeb()->ClientId.UniqueThread )
typedef int BOOL;
typedef void *HANDLE;
struct ntdll_thread_data { pthread_t pthread_id; int ps4_base, ps4_awaited; };
typedef struct { struct ntdll_thread_data GdiTebBatch; struct { HANDLE UniqueProcess, UniqueThread; } ClientId;
                 int server_base, running, prio, told; } TEB;
typedef struct { unsigned int ExitStatus; void *TebBaseAddress; struct { HANDLE UniqueProcess, UniqueThread; } ClientId;
                 int Priority, BasePriority; } THREAD_BASIC_INFORMATION;

static TEB tebs[4], *current;  /* (one real thread plays them all) */
static TEB *NtCurrentTeb( void ) { return current; }
static struct ntdll_thread_data *ntdll_get_thread_data( void ) { return &current->GdiTebBatch; }
static TEB *handles[1024];
static unsigned int requests;

static unsigned int wine_server_obj_handle( HANDLE h ) { return HandleToULong( h ); }
static TEB *by_handle( unsigned int h ) { return h == ~1u ? current : handles[h / 4]; }
struct reply { TEB *teb; int pid, base_priority; unsigned int exit_code; };
struct request { unsigned int handle; };
static unsigned int wine_server_call_( struct request *req, struct reply *reply )
{
    TEB *t = by_handle( req->handle );
    requests++;
    if (!t) return 0xc0000008;
    *reply = (struct reply){ t, 1, t->server_base, t->running ? STATUS_PENDING : 0 };
    return 0;
}
#define SERVER_START_REQ( type ) do { struct request req_, *req = &req_; struct reply reply_, *reply = &reply_;
#define SERVER_END_REQ } while (0)
#define wine_server_call( req ) wine_server_call_( req, reply )
#define wine_server_get_ptr( p ) (p)

static int ps4_new_thread_priority = 700;
static int pthread_getthreadid_np( void ) { return HandleToULong( current->ClientId.UniqueThread ); }
static int ps4_teb_tid( TEB *teb ) { return HandleToULong( teb->ClientId.UniqueThread ); }
#define pthread_self() ((pthread_t)(current - tebs + 1))
static void ps4_guard_own_priority( int tid, int prio ) { tebs[tid / 4 - 1].told = prio; }
static int scePthreadSetprio( pthread_t thread, int prio ) { tebs[thread - 1].prio = prio; return 0; }

typedef unsigned short WCHAR;
typedef struct { unsigned short Length, MaximumLength; WCHAR *Buffer; } UNICODE_STRING;
static struct params { UNICODE_STRING ImagePathName; } params;
static struct { struct params *ProcessParameters; } peb_, *peb = &peb_;
static BOOL is_wow64( void ) { return getenv( "TEST_WOW64" ) != NULL; }
int ps4_is_game_image( const char *image ) { return !strcmp( image, "Granny.exe" ); }
static int yields, yield_prio;
#define sched_yield() (yields++, yield_prio = current->prio)

#include SOURCE

#define check( cond ) do { if (!(cond)) { printf( "FAILED at line %d: %s\n", __LINE__, #cond ); exit( 1 ); } } while (0)

/* NtSetInformationThread( ThreadBasePriority ), as the source has it */
static int set_priority( HANDLE handle, int base )
{
    TEB *t;
    if (ps4_set_own_priority( handle, base )) return 0;
    requests++;
    if (!(t = by_handle( HandleToULong( handle ) ))) return -1;
    t->server_base = base;
    ps4_windows_priority( handle, FALSE, TRUE );
    return 0;
}
static int get_priority( HANDLE handle )
{
    TEB *t = by_handle( HandleToULong( handle ) );
    THREAD_BASIC_INFORMATION info = { STATUS_PENDING, t, { (HANDLE)1ul, t->ClientId.UniqueThread }, 8 + t->server_base, t->server_base };
    ps4_own_base( &info );
    check( info.Priority == 8 + info.BasePriority );
    return info.BasePriority;
}
#define H( n ) ((HANDLE)(unsigned long)((n) * 4))

int main( void )
{
    const char *env = getenv( "WINEPS4_QUICK_PRIORITY" ), *env2 = getenv( "WINEPS4_MAIN_FIRST" );
    const int quick = !(env && !strcmp( env, "0" ));
    const int first = env2 ? !strcmp( env2, "1" ) : !getenv( "TEST_WOW64" ) && !getenv( "WINEPS4_LIGHT_MODE" );
    const char *env3 = getenv( "WINEPS4_FIRST_PRIORITY" );
    const int own = !(env3 && !strcmp( env3, "0" ));  /* (v01.65: the first thread's, also when it doesn't go first) */
    static const char image[] = "C:\\Games\\Granny.exe";
    static WCHAR wide[sizeof(image)];
    int i;

    for (i = 0; image[i]; i++) wide[i] = image[i];
    params.ImagePathName = (UNICODE_STRING){ i * 2, i * 2, wide };
    peb->ProcessParameters = &params;

    for (i = 0; i < 4; i++)
    {
        tebs[i] = (TEB){ .ClientId = { (HANDLE)1ul, (HANDLE)(unsigned long)(i * 4 + 4) }, .running = 1, .prio = 700 };
        if (i) tebs[i].GdiTebBatch.pthread_id = i + 1;
        handles[i + 1] = &tebs[i];
    }
    current = &tebs[0];
    ps4_main_thread_first();
    check( tebs[0].prio == (first ? 695 : 700) );
    set_priority( GetCurrentThread(), 1 );
    check( tebs[0].prio == (first ? 685 : own ? 690 : 700) );  /* (before v01.65: no effect unless it goes first) */
    set_priority( GetCurrentThread(), 0 );
    /* it yields among the others, and goes before them again */
    ps4_yield();
    check( yields == 1 && yield_prio == 700 && tebs[0].prio == (first ? 695 : 700) );
    set_priority( GetCurrentThread(), 1 ); ps4_yield();
    check( yields == 2 && yield_prio == (first || own ? 690 : 700) && tebs[0].prio == (first ? 685 : own ? 690 : 700) );
    set_priority( GetCurrentThread(), 0 );
    current = &tebs[1]; ps4_yield(); check( yields == 3 && yield_prio == 700 && tebs[1].prio == 700 ); current = &tebs[0];

    /* (v01.65) a thread the game waits for (DXVK's for the shaders just asked for) is never put behind the game's others,
     * and hears of its own value all the same */
    current = &tebs[2]; tebs[2].GdiTebBatch.ps4_awaited = 1;
    set_priority( GetCurrentThread(), -2 ); check( tebs[2].prio == 700 && get_priority( GetCurrentThread() ) == -2 );
    set_priority( GetCurrentThread(), 1 ); check( tebs[2].prio == 690 );
    tebs[2].GdiTebBatch.ps4_awaited = 0; set_priority( GetCurrentThread(), -2 ); check( tebs[2].prio == 720 );
    set_priority( GetCurrentThread(), 0 ); check( tebs[2].prio == 700 );

    /* a worker that moves itself down and up around each task, by its own handle */
    current = &tebs[1];
    set_priority( H(2), -1 );
    requests = 0;
    for (i = 0; i < 1000; i++)
    {
        set_priority( H(2), 0 );  check( tebs[1].prio == 700 && tebs[1].told == 700 && get_priority( H(2) ) == 0 );
        set_priority( H(2), -1 ); check( tebs[1].prio == 710 && tebs[1].told == 710 && get_priority( H(2) ) == -1 );
    }
    check( requests == (quick ? 0 : 4000) );
    printf( "own priority: 2000 changes, %u requests\n", requests );
    set_priority( GetCurrentThread(), 2 );
    check( tebs[1].prio == 680 && get_priority( H(2) ) == 2 );
    set_priority( H(2), 15 );
    check( tebs[1].prio == 660 && get_priority( H(2) ) == 15 );

    /* another thread sees it, and sets it */
    set_priority( H(2), -1 ); set_priority( H(2), -2 );
    current = &tebs[2];
    check( get_priority( H(2) ) == -2 );
    set_priority( H(2), 1 );
    check( tebs[1].prio == 690 && get_priority( H(2) ) == 1 && tebs[2].prio == 700 );

    /* its handle is closed, and the number is another thread's now */
    current = &tebs[1];
    set_priority( H(2), 0 );
    handles[2] = NULL; ps4_forget_handle( H(2) );
    check( set_priority( H(2), -1 ) == -1 && tebs[1].prio == 700 );
    handles[2] = &tebs[3];
    set_priority( H(2), -1 );
    check( tebs[3].prio == 710 && tebs[1].prio == 700 && get_priority( H(2) ) == -1 );
    /* two handles that share a place in the table */
    handles[66] = &tebs[1];
    set_priority( H(66), -1 ); ps4_forget_handle( H(2) ); requests = 0; set_priority( H(66), 0 );
    check( tebs[1].prio == 700 && (!quick || !requests) );
    printf( "%s, %s: all as it should be\n", quick ? "quick" : "as before", first ? "main thread first" : "no thread first" );
    return 0;
}
