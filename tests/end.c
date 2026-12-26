/* Host test of ending programs (v01.64): the system's call for one never comes back (v01.63's Steam window), and
 * End task, the next programs' ends and closing WinePS4 go on. From the repository root:
 * sed -n '/^\/\* --- ending programs (v01.64)/,/^\/\* --- (ending programs)/p' port/ps4_spawn_desk.c > /tmp/end-source.h
 * clang -O1 -g -Wall -fsanitize=address,undefined -DSOURCE='"/tmp/end-source.h"' tests/end.c -o /tmp/end -lpthread && /tmp/end */
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

static int app_id = 1, asked[300], killed[1000], failed;
#define ok( cond, what ) do { if (!(cond)) { failed++; printf( "FAILED line %d: %s\n", __LINE__, what ); } } while (0)
static void ps4_thread_register( void ) {}
static void ps4_thread_name( const char *name ) { (void)name; }
static int sceSystemServiceKillLocalProcess( int app, int id )
{
    (void)app;
    __atomic_add_fetch( &asked[id], 1, __ATOMIC_SEQ_CST );
    if (id < 3) for (;;) pause();  /* (it stands in the kernel) */
    return 0;
}
static int fake_kill( int pid, int sig ) { (void)sig; return __atomic_add_fetch( &killed[pid], 1, __ATOMIC_SEQ_CST ) * 0; }
#define kill fake_kill
#include SOURCE

static double now( void ) { struct timespec t; clock_gettime( CLOCK_MONOTONIC, &t ); return t.tv_sec + t.tv_nsec / 1e9; }

int main( void )
{
    double start = now();
    int i, n;

    for (i = 0; i < 3; i++) end_process( i, 100 + i );  /* three that never end */
    ok( now() - start < 0.05, "End task comes back at once" );
    for (i = 3; i < 100; i++) end_process( i, 100 + i );
    ok( now() - start < 0.1, "so do the others" );
    for (n = 0; n < 100 && !__atomic_load_n( &killed[199], __ATOMIC_SEQ_CST ); n++) usleep( 10000 );
    usleep( 50000 );
    for (i = 3; i < 100; i++) ok( asked[i] == 1 && killed[100 + i] == 1, "ended, once" );
    end_process( -1, 500 );
    ok( killed[500] == 1, "one outside the 7: the kernel's hand, at once" );
    end_process( 200, 0 );
    usleep( 50000 );
    ok( asked[200] == 1 && !killed[0], "one that ends by itself: no signal" );
    end_process( 2, 0 );  /* a fourth that stands: every ender is taken */
    usleep( 50000 );
    start = now();
    for (i = 0; i < 200; i++) end_process( 201, 600 + i );
    ok( now() - start < 0.1, "with every ender standing too" );
    for (i = n = 0; i < 200; i++) n += killed[600 + i];
    ok( n == 200 - END_QUEUE, "past the queue: the signal alone" );
    printf( "ending programs: %d failed\n", failed );
    return failed != 0;
}
