/* Host test of WinePS4's fast waits (port/ps4_ntsync.c, the Wine tree's include/wine/ps4_fastsync.h; v01.57),
 * with futexes for the PS4's _umtx_op: processes killed at any moment while they use the table (one that held
 * its lock must not leave it held), a thread's blocks freed under it as wineserver does, waits that lost their
 * wake-up or their place in the list, and signals put off while the lock is held. From the repository root in WSL:
 * clang -O2 -g -Iport/include -I$HOME/wine-ps4-build/src/wine/include tests/fastsync.c -o /tmp/wineps4-fastsync \
 *     -lpthread && /tmp/wineps4-fastsync [kill|jail|blocks|healed|signals|stress|turns|twice|mixed|cost] */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#define FUTEX_WAIT 0
#define FUTEX_WAKE 1

#define PS4FS_TEST
struct ps4fs_timespec;
static int jailed;
static long long ps4fs_syscall( long long number, long long a, long long b, long long c, long long d, long long e )
{
    long ret = 0;

    switch (number)
    {
    case 37:  /* kill */
        if (jailed && a != getpid()) return -ESRCH;  /* (what the kernel says of processes in another jail) */
        ret = kill( (pid_t)a, (int)b );
        break;
    case 331: /* sched_yield */
        sched_yield();
        break;
    case 432: /* thr_self */
        *(long *)a = syscall( SYS_gettid );
        break;
    case 433: /* thr_kill */
        ret = syscall( SYS_tgkill, getpid(), a, b );
        break;
    case 454: /* _umtx_op */
        if (b == 3) ret = syscall( SYS_futex, a, FUTEX_WAKE, c, NULL, NULL, 0 );
        else
        {
            if (b == 2 ? *(volatile unsigned long long *)a != (unsigned long long)c
                       : *(volatile unsigned int *)a != (unsigned int)c) return 0;
            ret = syscall( SYS_futex, a, FUTEX_WAIT, (unsigned int)c, (struct timespec *)e, NULL, 0 );
            if (ret < 0 && errno == EAGAIN) ret = 0;
        }
        break;
    default:
        abort();
    }
    return ret < 0 ? -errno : ret;
}
#define __u64 table_u64  /* (glibc's headers bring Linux's own) */
#include "../port/ps4_ntsync.c"

int ps4_anon_shm( unsigned long long size )
{
    int fd = memfd_create( "table", 0 );
    return ftruncate( fd, size ) ? -1 : fd;
}
uint64_t sceKernelGetTscFrequency( void ) { return 1; }
int ps4_hold_signal( int sig ) { return 0; }

#define check( cond ) ((void)((cond) || (fail( #cond, __LINE__ ), 0)))
static const char *part = "";
static void fail( const char *what, int line )
{
    printf( "%s: FAILED at line %d: %s (lock %#llx)\n", part, line, what, H ? (unsigned long long)H->lock : 0 );
    fflush( stdout );
    _exit( 1 );
}
static void too_long( int sig )
{
    static const char msg[] = ": FAILED: stands still\n";
    (void)!write( 1, part, strlen( part ) );
    (void)!write( 1, msg, sizeof(msg) - 1 );
    _exit( 1 );
}

static int event( int manual, int signaled )
{
    struct ntsync_event_args a = { manual, signaled };
    return ps4ns_ioctl( 0, NTSYNC_IOC_CREATE_EVENT, &a );
}
static int sem( unsigned int count, unsigned int max )
{
    struct ntsync_sem_args a = { count, max };
    return ps4ns_ioctl( 0, NTSYNC_IOC_CREATE_SEM, &a );
}
static int set( int id ) { uint32_t prev; return ps4ns_ioctl( id, NTSYNC_IOC_EVENT_SET, &prev ); }
static int release_sem( int id ) { uint32_t n = 1; return ps4ns_ioctl( id, NTSYNC_IOC_SEM_RELEASE, &n ); }
static int wait_for( const int *ids, int count, int all, unsigned int tid, int ms )
{
    struct ntsync_wait_args a = { 0 };
    a.timeout = ms < 0 ? ~(uint64_t)0 : ns_now( 0 ) + ms * 1000000ull;
    a.objs = (uintptr_t)ids;
    a.count = count;
    a.owner = tid;
    if (ps4ns_ioctl( 0, all ? NTSYNC_IOC_WAIT_ALL : NTSYNC_IOC_WAIT_ANY, &a )) return -errno;
    return a.index;
}

static unsigned int blocks_used( void )
{
    unsigned int i, n = 0;
    for (i = 0; i < NS_WAITS; i++) n += !!W[i].used;
    return n;
}

/* the list and the blocks agree */
static void check_table( void )
{
    static unsigned int seen[NS_SLOTS];
    unsigned int i, n = 0, listed = 0, prev = 0;
    sigset_t old;

    ns_lock( &old );
    for (i = H->head; i; prev = i, i = W[i - 1].next)
    {
        check( listed++ < NS_WAITS && W[i - 1].used && !W[i - 1].state && W[i - 1].prev == prev );
    }
    check( H->tail == prev );
    for (i = 0; i < NS_WAITS; i++) n += W[i].used && !W[i].state;
    check( n == listed );
    /* the slots' counts are those of the list */
    for (i = H->head; i; i = W[i - 1].next)
    {
        for (n = 0; n < W[i - 1].count; n++) seen[W[i - 1].objs[n] & (NS_SLOTS - 1)]++;
        if (W[i - 1].alert) seen[W[i - 1].alert & (NS_SLOTS - 1)]++;
    }
    for (i = 0; i < NS_SLOTS; i++)
    {
        check( O[i].waits == seen[i] );
        check( !O[i].waiter || (O[i].waits == 1 && ps4fs_waits_on( &W[O[i].waiter - 1], PS4NS_ID_BASE | O[i].gen << NS_SLOT_BITS | i )) );
        seen[i] = 0;
    }
    ns_unlock( &old );
}

/* --- processes killed at any moment --- */

static struct { volatile unsigned int turns[8]; volatile int stop; } *shared;
static int ping[4], pong[4], any[8];

static void *hammer( void *arg )
{
    const unsigned int tid = (unsigned int)(uintptr_t)arg;
    unsigned int seed = tid;
    for (;;)
    {
        const int k = rand_r( &seed ) & 7;
        if (rand_r( &seed ) & 1) set( any[k] );
        else wait_for( any + (k & 6), 2, rand_r( &seed ) & 1, tid, rand_r( &seed ) & 1 );
    }
    return NULL;
}

struct player { int in, out, n; unsigned int tid; };
static void *play( void *arg )
{
    struct player *p = arg;
    while (!shared->stop)
    {
        check( wait_for( &p->in, 1, 0, p->tid, -1 ) == 0 );
        shared->turns[p->n]++;
        set( p->out );
    }
    return NULL;
}

static void test_kill( void )
{
    enum { ROUNDS = 1500 };
    pthread_t thread;
    unsigned int i, k, last[8];
    pid_t player, victim;

    shared = mmap( NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0 );
    for (i = 0; i < 4; i++) ping[i] = event( 0, 0 ), pong[i] = event( 0, 0 );
    for (i = 0; i < 8; i++) any[i] = event( i & 1, 0 );
    if (!(player = fork()))  /* a program that goes on: four pairs of threads, each waking the other */
    {
        static struct player p[8];
        my_pid = getpid(); ns_me = 0;
        for (i = 0; i < 8; i++)
        {
            p[i] = (struct player){ i & 1 ? pong[i / 2] : ping[i / 2], i & 1 ? ping[i / 2] : pong[i / 2], i, 0x100 + i };
            pthread_create( &thread, NULL, play, &p[i] );
        }
        pause();
    }
    for (i = 0; i < 4; i++) set( ping[i] );
    for (i = 0; i < ROUNDS; i++)
    {
        const struct timespec life = { 0, 200000 + rand() % 2000000 };
        alarm( 20 );
        if (!(victim = fork()))
        {
            my_pid = getpid(); ns_me = 0;
            for (k = 0; k < 2; k++) pthread_create( &thread, NULL, hammer, (void *)(uintptr_t)(0x200 + k) );
            hammer( (void *)0x202 );
        }
        nanosleep( &life, NULL );
        kill( victim, SIGKILL );
        waitpid( victim, NULL, 0 );
        for (k = 0; k < 3; k++) ps4ns_thread_gone( 0x200 + k );  /* (wineserver's, for each of its threads) */
        check_table();
    }
    check( blocks_used() <= 8 );
    for (i = 0; i < 8; i++) last[i] = shared->turns[i];
    alarm( 20 );
    for (i = 0; i < 8; i++) while (shared->turns[i] < last[i] + 100) usleep( 1000 );
    kill( player, SIGKILL );
    waitpid( player, NULL, 0 );
    for (i = 0; i < 8; i++) ps4ns_thread_gone( 0x100 + i );
    check_table();
    check( !blocks_used() );
    printf( "kill: %u processes killed while using the table, %u of them held its lock: the others go on\n",
            ROUNDS, H->n_broken );
}

/* --- a process that sees no other must not take the lock from a living one --- */

static void test_jail( void )
{
    sigset_t old;
    pid_t child;
    int status;

    alarm( 20 );
    ns_lock( &old );
    if (!(child = fork()))
    {
        my_pid = getpid(); ns_me = 0;
        jailed = 1;
        ns_lock( &old );
        ns_unlock( &old );
        _exit( 0 );
    }
    usleep( 1500000 );
    check( PS4FS_PID_OF( H->lock ) == my_pid && !waitpid( child, &status, WNOHANG ) );
    ns_unlock( &old );
    waitpid( child, &status, 0 );
    check( !status && !H->lock );
    printf( "jail: a process that sees no other leaves the lock to the one that holds it\n" );
}

/* --- a thread's blocks freed by wineserver while the thread is still there --- */

static volatile int results[2];
static int sleep_on, other_on;
static void *sleeper( void *arg )
{
    results[0] = wait_for( &sleep_on, 1, 0, 0x300, -1 );
    return NULL;
}
static void *other( void *arg )
{
    results[1] = wait_for( &other_on, 1, 0, 0x301, -1 );
    return NULL;
}

static void test_blocks( void )
{
    pthread_t a, b;
    unsigned int i;
    sigset_t old;

    alarm( 20 );
    /* the thread sleeps, wineserver ends it (its SIGQUIT is late) and another thread takes the block */
    sleep_on = event( 0, 0 );
    other_on = event( 0, 0 );
    results[0] = results[1] = 1000;
    pthread_create( &a, NULL, sleeper, NULL );
    while (!H->head) usleep( 1000 );
    H->next_wait = H->head - 1;  /* (the next wait gets the same block) */
    ps4ns_thread_gone( 0x300 );
    pthread_create( &b, NULL, other, NULL );
    while (!H->head) usleep( 1000 );
    pthread_join( a, NULL );     /* (it sees its end within 200 ms) */
    check( results[0] == -EINVAL );
    check_table();
    check( blocks_used() == 1 );
    set( other_on );
    pthread_join( b, NULL );
    check( results[1] == 0 );
    /* a thread that died between its wake-up and the block's return: the block isn't lost */
    for (i = 0; i < 3 * NS_WAITS; i++)
    {
        struct ps4fs_wait *w;
        ns_lock( &old );
        w = &W[i % NS_WAITS];
        check( !w->used );
        w->used = 1; w->tid = 0x400; w->state = 1; w->pid = my_pid;
        ns_unlock( &old );
        if (i % 8 == 7) ps4ns_thread_gone( 0x400 );
    }
    check( blocks_used() == 0 );
    printf( "blocks: a dying thread's blocks are freed once, and none is lost\n" );
}

/* --- a wait whose wake-up or place in the list was lost goes on by itself --- */

static void test_healed( void )
{
    pthread_t a, b;
    unsigned int before = H->n_healed;
    sigset_t old;

    alarm( 20 );
    sleep_on = event( 0, 0 );
    other_on = event( 0, 0 );
    results[0] = results[1] = 1000;
    pthread_create( &a, NULL, sleeper, NULL );
    while (!H->head) usleep( 1000 );
    pthread_create( &b, NULL, other, NULL );
    while (H->head == H->tail) usleep( 1000 );
    ns_lock( &old );
    ps4fs_get( O, sleep_on )->a = 1;             /* signaled, and no one told */
    H->tail = H->head;                           /* the second fell out of the list */
    W[H->head - 1].next = 0;
    ps4fs_get( O, other_on )->waits = 0;         /* (and its object's count is lost) */
    ns_unlock( &old );
    set( other_on );
    pthread_join( a, NULL );
    pthread_join( b, NULL );
    check( results[0] == 0 && results[1] == 0 && H->n_healed == before + 2 );
    check_table();
    printf( "healed: a missed wake-up and a wait out of the list both go on\n" );
}

/* --- signals while the lock is held --- */

static volatile sig_atomic_t came, put_off;
static void on_signal( int sig )
{
    if (ps4ns_defer_signal( sig, 0x500 )) { put_off++; return; }
    came |= 1 << (sig == 30 ? 4 : sig);
}

static void test_signals( void )
{
    static const int sigs[] = { 2, 3, 30 };
    sigset_t old;
    unsigned int i;

    alarm( 20 );
    for (i = 0; i < 3; i++) signal( sigs[i], on_signal );
    ns_lock( &old );
    for (i = 0; i < 3; i++) raise( sigs[i] );
    check( put_off == 3 && !came );
    ns_unlock( &old );
    check( came == (1 << 2 | 1 << 3 | 1 << 4) );
    check( !H->lock );
    /* wow64.dll's holder: its Windows thread id */
    came = put_off = 0;
    ps4fs_lock( H, 0x80000500, my_pid );
    raise( 30 );
    check( put_off == 1 && !came );
    check( ps4fs_unlock( H ) == 1u << 30 );
    raise( 30 );
    check( came == 1 << 4 );
    for (i = 0; i < 3; i++) signal( sigs[i], SIG_DFL );
    printf( "signals: SIGINT, SIGQUIT and SIGUSR1 wait for the unlock\n" );
}

/* --- threads and processes that hand one another tokens: none lost, none made --- */

static int stock[4];
static void *carrier( void *arg )
{
    const unsigned int tid = (unsigned int)(uintptr_t)arg;
    unsigned int seed = tid, i;
    for (i = 0; i < 20000; i++)
    {
        const int k = rand_r( &seed ) % 3, two = rand_r( &seed ) & 1;
        const int ret = wait_for( stock + k, 2, two, tid, rand_r( &seed ) & 3 ? -1 : 0 );
        if (ret < 0) { check( ret == -ETIMEDOUT ); continue; }
        if (two) release_sem( stock[k] ), release_sem( stock[k + 1] );
        else release_sem( stock[k + ret] );
    }
    return NULL;
}

static void test_stress( void )
{
    pthread_t threads[8];
    unsigned int i, k;
    pid_t children[2];
    int status;

    alarm( 100 );
    for (i = 0; i < 4; i++) stock[i] = sem( 2, 8 );
    for (k = 0; k < 2; k++) if (!(children[k] = fork()))
    {
        my_pid = getpid(); ns_me = 0;
        for (i = 0; i < 8; i++) pthread_create( &threads[i], NULL, carrier, (void *)(uintptr_t)(0x600 + k * 8 + i) );
        for (i = 0; i < 8; i++) pthread_join( threads[i], NULL );
        _exit( 0 );
    }
    for (k = 0; k < 2; k++) { waitpid( children[k], &status, 0 ); check( !status ); }
    for (i = 0; i < 4; i++) check( ps4fs_get( O, stock[i] )->a == 2 );
    check( !H->head && !blocks_used() && !H->lock );
    printf( "stress: 16 threads of two processes, 320000 waits: every token is back, %u healed\n", H->n_healed );
}

/* --- events that are set or reset already, while others wait: no wake-up is lost to the way without the lock --- */

static int turn_event[2];
static volatile unsigned int turn_data[2], turns_done[2];
static void *turner( void *arg )
{
    /* data, then SetEvent; the other: ResetEvent, then the data, then the wait: Windows code's usual manual event */
    const int me = (int)(uintptr_t)arg;
    unsigned int n;
    for (n = 1; n <= 300000; n++)
    {
        turn_data[!me] = n;
        set( turn_event[!me] );
        if (n % 3 == 0) set( turn_event[!me] );  /* (set already, most of the time) */
        for (;;)
        {
            uint32_t prev;
            ps4ns_ioctl( turn_event[me], NTSYNC_IOC_EVENT_RESET, &prev );
            if (n % 5 == 0) ps4ns_ioctl( turn_event[me], NTSYNC_IOC_EVENT_RESET, &prev );
            if (turn_data[me] >= n) break;
            check( wait_for( &turn_event[me], 1, 0, 0x700 + me, -1 ) == 0 );
        }
        turns_done[me] = n;
    }
    return NULL;
}

static void test_turns( void )
{
    const unsigned int before = H->n_healed;
    pthread_t threads[2];
    unsigned int i;

    alarm( 60 );
    for (i = 0; i < 2; i++) turn_event[i] = event( 1, 0 );
    for (i = 0; i < 2; i++) pthread_create( &threads[i], NULL, turner, (void *)(uintptr_t)i );
    for (i = 0; i < 2; i++) pthread_join( threads[i], NULL );
    check( H->n_healed == before );
    check_table();
    printf( "turns: two threads, 300000 turns on manual events, set and reset twice at times: no wake-up lost\n" );
}

/* --- two threads asleep on one auto-reset event, two others set it at the same moment: both go on, as on Windows
 * (SetEvent looks at an event without the lock: it must not take the moment in which another's SetEvent has set the
 * event and not yet handed it to its waiter for "set already") --- */

enum { TWICE_ROUNDS = 30000 };
static int twice_event;
static volatile unsigned int twice_go, twice_set, twice_met, twice_rounds = TWICE_ROUNDS;
static void *twice_sleeper( void *arg )
{
    unsigned int n;
    for (n = 0; n < twice_rounds; n++)
    {
        while (twice_go / 2 < n) sched_yield();
        check( wait_for( &twice_event, 1, 0, 0xb00 + (unsigned int)(uintptr_t)arg, -1 ) == 0 );
        __sync_fetch_and_add( &twice_met, 1 );
    }
    return NULL;
}
static void *twice_setter( void *arg )
{
    unsigned int n;
    for (n = 0; n < twice_rounds; n++)
    {
        while (twice_go < 2 * n + 1) __builtin_ia32_pause();
        set( twice_event );
        __sync_fetch_and_add( &twice_set, 1 );
    }
    return NULL;
}

static void test_twice( void )
{
    pthread_t threads[4];
    const uint64_t begin = ns_now( 0 );
    unsigned int i, n;

    alarm( 100 );
    twice_event = event( 0, 0 );
    for (i = 0; i < 4; i++) pthread_create( &threads[i], NULL, i < 2 ? twice_sleeper : twice_setter, (void *)(uintptr_t)i );
    for (n = 0; n < twice_rounds; n++)
    {
        uint64_t start;
        if (ns_now( 0 ) - begin > 50000000000ull) twice_rounds = n + 1;  /* (a busy PC: the last round) */
        while (*(volatile unsigned int *)&O[twice_event & (NS_SLOTS - 1)].waits != 2) sched_yield();
        twice_go = 2 * n + 1;
        while (twice_set < 2 * n + 2) __builtin_ia32_pause();
        for (start = ns_now( 0 ); twice_met < 2 * n + 2;)
            /* (2 s: on a busy PC a thread that was woken comes late. No SetEvent to help it along: with 20 ms and one, a
             * thread that only came late left the event set, and the test stood still) */
            check( ns_now( 0 ) - start < 2000000000ull );
        twice_go = 2 * n + 2;
    }
    for (i = 0; i < 4; i++) pthread_join( threads[i], NULL );
    check( n >= 500 );
    printf( "twice: %u times two SetEvents at once for two sleeping threads: none left asleep\n", n );
    check_table();
}

/* --- everything at once, at random, in two processes: whenever the lock is free, no wait in the list can be met
 * (a wake-up would have been lost), and the slots' counts are those of the list --- */

enum { MIXED_OBJECTS = 14, MIXED_THREADS = 8 };
static struct { int id[MIXED_OBJECTS]; volatile int stop; volatile unsigned int ops, waits, met; } *mixed;
static void *mixed_thread( void *arg )
{
    const unsigned int tid = 0xc00 + (unsigned int)(uintptr_t)arg;
    unsigned int seed = tid * 7919, held[3] = { 0 }, i, n = 0;

    while (!mixed->stop)
    {
        const unsigned int r = rand_r( &seed ), k = r % MIXED_OBJECTS, how = r >> 8 & 15;
        n++;
        if (how < 7)  /* 0-3 semaphores, 4-7 auto-reset events, 8-10 manual ones, 11-13 mutexes */
        {
            uint32_t prev = 1;
            struct ntsync_mutex_args m = { tid, 0 };
            if (k < 4) ps4ns_ioctl( mixed->id[k], NTSYNC_IOC_SEM_RELEASE, &prev );
            else if (k < 11) ps4ns_ioctl( mixed->id[k], how < 4 ? NTSYNC_IOC_EVENT_SET : how < 6 ? NTSYNC_IOC_EVENT_RESET
                                          : NTSYNC_IOC_EVENT_PULSE, &prev );
            else if (held[k - 11])
            {
                check( !ps4ns_ioctl( mixed->id[k], NTSYNC_IOC_MUTEX_UNLOCK, &m ) );
                held[k - 11]--;
            }
        }
        else if (how == 7 && k >= 4 && !(r >> 16 & 31))  /* one goes and comes back under another number */
        {
            const int old = mixed->id[k];
            if (k < 11 && __sync_bool_compare_and_swap( &mixed->id[k], old, 0 ))
            {
                ps4ns_destroy( old );
                mixed->id[k] = event( k >= 8, 0 );
            }
        }
        else
        {
            const int count = 1 + (r >> 16) % 4, all = (r >> 20 & 3) == 0;
            struct ntsync_wait_args a = { 0 };
            int ids[4], which[4], ret;
            for (i = 0; i < count; i++) ids[i] = mixed->id[which[i] = (k + i * 3) % MIXED_OBJECTS];
            a.objs = (uintptr_t)ids; a.count = count; a.owner = tid; a.pad = 2; a.timeout = (r >> 22 & 255) * 10000;
            if (!(r >> 24 & 7)) a.pad = 1;
            if (!(r >> 27 & 3)) a.alert = mixed->id[8];
            mixed->waits++;
            ret = ps4ns_ioctl( 0, all ? NTSYNC_IOC_WAIT_ALL : NTSYNC_IOC_WAIT_ANY, &a );
            if (!ret) mixed->met++;
            if (!ret && all && a.index != count) { for (i = 0; i < count; i++) if (which[i] >= 11) held[which[i] - 11]++; }
            else if (!ret && a.index < count && which[a.index] >= 11) held[which[a.index] - 11]++;
        }
    }
    for (i = 0; i < 3; i++) while (held[i]--)
    {
        struct ntsync_mutex_args m = { tid, 0 };
        check( !ps4ns_ioctl( mixed->id[11 + i], NTSYNC_IOC_MUTEX_UNLOCK, &m ) );
    }
    __sync_fetch_and_add( &mixed->ops, n );
    return NULL;
}

static void test_mixed( void )
{
    const uint64_t end = ns_now( 0 ) + 15000000000ull;
    static unsigned int seen[NS_SLOTS];
    pthread_t threads[MIXED_THREADS];
    unsigned int i, k, n, length, slot, looks = 0, listed = 0;
    struct ps4fs_obj *o;
    sigset_t old;
    pid_t other;

    alarm( 60 );
    mixed = mmap( NULL, sizeof(*mixed), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0 );
    for (i = 0; i < MIXED_OBJECTS; i++)
    {
        struct ntsync_mutex_args m = { 0, 0 };
        mixed->id[i] = i < 4 ? sem( 0, 1000000 ) : i < 11 ? event( i >= 8, 0 ) : ps4ns_ioctl( 0, NTSYNC_IOC_CREATE_MUTEX, &m );
    }
    fflush( stdout );
    if (!(other = fork())) { my_pid = getpid(); ns_me = 0; alarm( 60 ); }
    for (i = 0; i < MIXED_THREADS; i++) pthread_create( &threads[i], NULL, mixed_thread, (void *)(uintptr_t)(i + (other ? 0 : 100)) );
    while (other && ns_now( 0 ) < end)
    {
        ns_lock( &old );
        for (i = H->head, length = 0; i; i = W[i - 1].next)
        {
            const struct ps4fs_wait *w = &W[i - 1];
            check( ++length <= NS_WAITS && w->used && !w->state );
            for (k = n = 0; k < w->count; k++) n += (o = ns_get( w->objs[k] )) && ns_can_take( o, w->tid );
            check( w->all ? n < w->count : !n );
            check( !w->alert || !(o = ns_get( w->alert )) || !ns_can_take( o, w->tid ) );
            for (k = 0; k < w->count; k++) seen[w->objs[k] & (NS_SLOTS - 1)]++;
            if (w->alert) seen[w->alert & (NS_SLOTS - 1)]++;
            listed++;
        }
        for (i = 0; i < MIXED_OBJECTS; i++)
            if ((o = ns_get( mixed->id[i] ))) check( o->waits == seen[o - O] && (!o->waiter || o->waits == 1) );
        for (i = H->head; i; i = W[i - 1].next)
            for (k = 0; k <= W[i - 1].count; k++)
                if ((slot = (k < W[i - 1].count ? W[i - 1].objs[k] : W[i - 1].alert) & (NS_SLOTS - 1)))
                    check( O[slot].waits == seen[slot] );
        for (i = H->head; i; i = W[i - 1].next)
        {
            for (k = 0; k < W[i - 1].count; k++) seen[W[i - 1].objs[k] & (NS_SLOTS - 1)] = 0;
            if (W[i - 1].alert) seen[W[i - 1].alert & (NS_SLOTS - 1)] = 0;
        }
        looks++;
        ns_unlock( &old );
        usleep( 20 );
    }
    if (other) mixed->stop = 1;
    for (i = 0; i < MIXED_THREADS; i++) pthread_join( threads[i], NULL );
    if (!other) _exit( 0 );
    check( waitpid( other, (int *)&n, 0 ) == other && !n );
    check_table();
    check( !blocks_used() );
    printf( "mixed: %u operations and waits (%u waits, %u met), %u looks at the table saw %u waits: none that could be met\n",
            mixed->ops, mixed->waits, mixed->met, looks, listed );
}

/* --- what an operation takes while many threads sleep (WINEPS4_SYNC_WALK=1: the table as before v01.58) --- */

enum { SLEEPERS = 200 };
static int asleep_on[SLEEPERS], bed_time, pair[2];
static void *sleeps( void *arg )
{
    const unsigned int n = (unsigned int)(uintptr_t)arg;
    int ids[2] = { asleep_on[n], bed_time };
    wait_for( ids, 2, 0, 0x800 + n, -1 );
    return NULL;
}
static volatile unsigned long long op_ns, op_count;
static void *busy( void *arg )
{
    const int mine = event( 0, 0 );
    const uint64_t start = ns_now( 0 );
    uint32_t prev;
    unsigned int i;
    for (i = 0; i < 100000; i++)
    {
        set( mine );
        wait_for( &mine, 1, 0, 0x900 + (unsigned int)(uintptr_t)arg, 0 );
        ps4ns_ioctl( mine, NTSYNC_IOC_EVENT_RESET, &prev );
    }
    __sync_fetch_and_add( &op_ns, ns_now( 0 ) - start );
    __sync_fetch_and_add( &op_count, 3 * i );
    return NULL;
}
static void *ping_back( void *arg )
{
    unsigned int i;
    for (i = 0; i < 50000; i++) { wait_for( &pair[0], 1, 0, 0xa00, -1 ); set( pair[1] ); }
    return NULL;
}

static void test_cost( void )
{
    pthread_t threads[SLEEPERS], others[8];
    unsigned int i, way, n;
    uint64_t start;

    alarm( 100 );
    bed_time = event( 1, 0 );
    for (i = 0; i < SLEEPERS; i++)
    {
        asleep_on[i] = event( 0, 0 );
        pthread_create( &threads[i], NULL, sleeps, (void *)(uintptr_t)i );
    }
    while (blocks_used() < SLEEPERS) usleep( 1000 );
    for (way = 0; way < 2; way++)
    {
        H->plain = !way;
        for (n = 1; n <= 6; n += 5)
        {
            op_ns = op_count = 0;
            for (i = 0; i < n; i++) pthread_create( &others[i], NULL, busy, (void *)(uintptr_t)i );
            for (i = 0; i < n; i++) pthread_join( others[i], NULL );
            printf( "cost: %s: %u sleep, %u threads set, take and reset events of their own: %.0f ns a call\n",
                    way ? "now" : "as before", SLEEPERS, n, (double)op_ns / op_count );
        }
        for (i = 0; i < 2; i++) pair[i] = event( 0, 0 );
        pthread_create( &others[0], NULL, ping_back, NULL );
        start = ns_now( 0 );
        for (i = 0; i < 50000; i++) { set( pair[0] ); wait_for( &pair[1], 1, 0, 0xa01, -1 ); }
        printf( "cost: %s: there and back between two threads: %.1f us\n", way ? "now" : "as before", (ns_now( 0 ) - start) / 50000 / 1000.0 );
        pthread_join( others[0], NULL );
    }
    set( bed_time );
    for (i = 0; i < SLEEPERS; i++) pthread_join( threads[i], NULL );
    check_table();
    check( !blocks_used() );
}

int main( int argc, char **argv )
{
    static const struct { const char *name; void (*run)( void ); } parts[] =
        { { "kill", test_kill }, { "jail", test_jail }, { "blocks", test_blocks }, { "healed", test_healed },
          { "signals", test_signals }, { "stress", test_stress }, { "turns", test_turns }, { "twice", test_twice }, { "mixed", test_mixed },
          { "cost", test_cost } };
    unsigned int i;

    setvbuf( stdout, NULL, _IONBF, 0 );
    signal( SIGALRM, too_long );
    check( ps4ns_device_fd() >= 0 );
    for (i = 0; i < sizeof(parts) / sizeof(parts[0]); i++)
        if (argc < 2 || !strcmp( argv[1], parts[i].name )) part = parts[i].name, parts[i].run();
    return 0;
}
