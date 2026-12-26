/* WinePS4: fast waits (v01.09). Linux's ntsync driver in shared memory, for Wine's in-process
 * synchronization (dlls/ntdll/unix/sync.c, server/inproc_sync.c).
 *
 * Without it every Windows event, mutex and semaphore call (WaitForSingleObject, SetEvent, ReleaseMutex,
 * ReleaseSemaphore) is a request to wineserver: a round trip through a pipe to the desktop's one server
 * thread. GTA IV makes ~17,500 of them a second; the server's thread ran at 93% of a core and the game's
 * threads waited on it (v01.08's request profile: select 51%, release_mutex 26%, event_op 11%,
 * release_semaphore 6%). Here the objects live in one table of shared memory that wineserver creates and
 * sends every process (as Linux's /dev/ntsync is sent); the processes change and wait on them themselves.
 *
 * - One lock for the table (as the driver's wait-all lock), held for a few hundred instructions; signals
 *   are blocked while it is held (a signal handler of Wine's may call wineserver, which may need it).
 * - A wait that can't be met at once takes a wait block (its objects, its thread) into a list in arrival
 *   order and sleeps on its own word with _umtx_op (shared: across processes). Whoever changes an object
 *   takes for the blocks that wait on it what they wait for (as the driver does) and wakes them. (v01.58)
 *   It finds them by the count the object's slot keeps, not by a walk through the whole list, wakes them after
 *   the unlock, and a woken thread gives its block back without the lock. WINEPS4_SYNC_WALK=1: as before.
 * - A sleeping waiter wakes every 200 ms by itself too: a lost wake-up costs time, not a hang. (v01.57) And
 *   each second it looks whether what it waits for is there and it is still in the list (ns_look_again).
 * - Objects are numbers: PS4NS_ID_BASE | generation << 15 | slot. wineserver frees an object when its last
 *   handle goes; a number of a freed slot no longer matches (its generation moved on).
 *
 * Settings > Fast waits (WINEPS4_FAST_SYNC=0: off, every wait through wineserver as before). */

#include <errno.h>
#include <stddef.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <linux/ntsync.h>

extern int ps4_anon_shm( unsigned long long size );
extern int ps4_hold_signal( int sig );  /* (ps4-kit's) */

#include "wine/ps4_fastsync.h"   /* (the Wine tree's include/: the table, shared with dlls/wow64/sync.c) */

#define NS_SLOTS       PS4FS_SLOTS
#define NS_SLOT_BITS   PS4FS_SLOT_BITS
#define NS_GEN_MASK    PS4FS_GEN_MASK
#define NS_WAITS       PS4FS_WAITS
#define NS_MAGIC       PS4FS_MAGIC

enum { T_FREE = PS4FS_FREE, T_SEM = PS4FS_SEM, T_MUTEX = PS4FS_MUTEX, T_EVENT = PS4FS_EVENT };

_Static_assert( sizeof(struct ps4fs_head) == 4096, "the table's head" );

#define NS_SIZE  (sizeof(struct ps4fs_head) + NS_SLOTS * sizeof(struct ps4fs_obj) + NS_WAITS * sizeof(struct ps4fs_wait))

static struct ps4fs_head *H;
static struct ps4fs_obj *O;
static struct ps4fs_wait *W;
static int device_fd = -2;
static int my_pid;

/* --- the kernel's _umtx_op on a shared word (not _PRIVATE: across processes) --- */

static int umtx_wait( volatile uint32_t *addr, uint32_t val, const struct timespec *rel )
{
    return (int)ps4fs_syscall( PS4FS_SYS_umtx_op, (long long)addr, PS4FS_UMTX_WAIT_UINT, val, 0, (long long)rel );
}

/* --- the table's lock --- */

/* (v01.13) While a thread holds the table's lock, Wine's signal handlers that could come back to it (SIGUSR1:
 * suspend and system APCs, SIGQUIT: the thread's end, SIGINT) wait: ps4ns_defer_signal (dlls/ntdll/unix/
 * signal_x86_64.c) notes the signal and returns, and the unlock sends it again to the thread. Two system calls
 * an operation fewer than blocking signals (v01.09-v01.12); WINEPS4_SYNC_SIGMASK=1: blocked as before.
 * (v01.14) The note is kept in the lock word itself (its high half), next to who holds it, so that wow64.dll's
 * 32-bit fast path, which takes the lock in Windows code, gets its signals deferred the same way. */
static __thread unsigned int ns_me;  /* the thread's kernel id: the lock's holder while this thread holds it */
static int ns_mask = -1;

static int ns_mask_on( void )
{
    if (ns_mask < 0)
    {
        const char *env = getenv( "WINEPS4_SYNC_SIGMASK" );
        ns_mask = env && !strcmp( env, "1" );
    }
    return ns_mask;
}

static unsigned int ns_self( void )
{
    if (!ns_me)
    {
        long id = 0;
        ps4fs_syscall( PS4FS_SYS_thr_self, (long long)&id, 0, 0, 0, 0 );
        ns_me = (unsigned int)id & 0x7fffffff;
        if (!ns_me) ns_me = 1;
    }
    return ns_me;
}

/* a signal for this thread (wintid: its Windows thread id): 1 if it holds the lock, the signal noted.
 * (v01.57) Also while it is in ps4-kit's heap or stdio, whose locks the whole process shares: a thread ended
 * there (TerminateThread, the program's exit) kept the lock for good, and one a garbage collector suspended
 * there kept it until the collector, which may need it, was done. ps4-kit sends the signal again as the
 * thread leaves. Settings > Diagnostics > Threads stopped outside the heap (WINEPS4_HOLD_SIGNALS=0: off) */
int ps4ns_defer_signal( int sig, unsigned int wintid )
{
    static int hold = -1;

    if (hold < 0)
    {
        const char *env = getenv( "WINEPS4_HOLD_SIGNALS" );
        hold = !(env && !strcmp( env, "0" ));
    }
    if (hold && ps4_hold_signal( sig )) return 1;
    if (!H) return 0;
    return ps4fs_note_signal( H, ns_me, my_pid, sig ) || ps4fs_note_signal( H, 0x80000000u | wintid, my_pid, sig );
}

static void ns_lock( sigset_t *old )
{
    if (ns_mask_on())
    {
        sigset_t all;
        sigfillset( &all );
        pthread_sigmask( SIG_BLOCK, &all, old );
    }
    ps4fs_lock( H, ns_self(), my_pid );
}

/* (v01.58) the threads that go on are woken after the unlock, but before a signal that came meanwhile is
 * sent again: it may suspend this thread for long */
static void ns_unlock_wake( const sigset_t *old, struct ps4fs_wakes *wakes )
{
    unsigned int sigs = ps4fs_unlock( H );
    int sig;

    if (wakes) ps4fs_wake_all( wakes );
    if (ns_mask)
        pthread_sigmask( SIG_SETMASK, old, NULL );
    else if (sigs)
        for (sig = 1; sig < 32; sig++)
            if (sigs & (1u << sig)) pthread_kill( pthread_self(), sig );
}

static void ns_unlock( const sigset_t *old )
{
    ns_unlock_wake( old, NULL );
}

/* --- objects (include/wine/ps4_fastsync.h) --- */

#define ns_get( id )            ps4fs_get( O, id )
#define ns_can_take             ps4fs_can_take
#define ns_take                 ps4fs_take
#define ns_list_remove( w )     ps4fs_list_remove( H, O, W, w )
#define ns_try_meet( w )        ps4fs_try_meet( H, O, W, w, NULL )

static int ns_create( uint32_t type, uint32_t a, uint32_t b )
{
    uint32_t n, slot;
    sigset_t old;
    int id = -1;

    ns_lock( &old );
    for (n = 0; n < NS_SLOTS - 1; n++)
    {
        slot = 1 + (H->next_slot + n) % (NS_SLOTS - 1);
        if (O[slot].type != T_FREE) continue;
        O[slot].gen = (O[slot].gen + 1) & NS_GEN_MASK;
        O[slot].type = type;
        O[slot].a = a;
        O[slot].b = b;
        O[slot].dead = 0;
        H->next_slot = slot;
        H->used++;
        id = PS4NS_ID_BASE | (O[slot].gen << NS_SLOT_BITS) | slot;
        break;
    }
    if (id == -1) H->n_full++;
    ns_unlock( &old );
    if (id == -1)
    {
        static int told;
        if (!told++) fprintf( stderr, "wineps4: fast waits: the table's %u objects are all in use\n", NS_SLOTS - 1 );
        errno = EMFILE;
    }
    return id;
}

void ps4ns_destroy( int id )
{
    struct ps4fs_obj *o;
    sigset_t old;

    if (!H) return;
    ns_lock( &old );
    if ((o = ns_get( id )))
    {
        o->type = T_FREE;
        o->gen = (o->gen + 1) & NS_GEN_MASK;  /* (numbers of it held anywhere no longer match) */
        H->used--;
    }
    ns_unlock( &old );
}

/* a thread died: its wait blocks go (wineserver, as it abandons the thread's mutexes) */
void ps4ns_thread_gone( unsigned int tid )
{
    uint32_t i;
    sigset_t old;

    if (!H) return;
    ns_lock( &old );
    for (i = 0; i < NS_WAITS; i++)
    {
        struct ps4fs_wait *w = &W[i];
        /* (v01.57) one whose wait was met too: its thread died before it gave the block back, and it was lost.
         * The serial tells a thread that isn't quite gone yet (its SIGQUIT is still to come) that the block
         * is no longer its own: it freed or waited on what another thread had taken by then */
        if (!w->used || w->tid != tid) continue;
        if (!w->state)
        {
            ns_list_remove( w );
            w->serial++;
            w->used = 0;
        }
        else  /* (v01.58: unless its thread is just giving it back itself) */
        {
            const uint32_t ticket = w->used;
            if (ticket && __sync_bool_compare_and_swap( &w->used, ticket, 0 )) w->serial++;
        }
    }
    i = H->n_broken;
    ns_unlock( &old );
    {
        static uint32_t told;  /* (wineserver's one thread) */
        if (i != told)
            fprintf( stderr, "wineps4: fast waits: a process died holding the table's lock; its lock was taken back and the "
                     "waits put in order (%u in all)\n", told = i );
    }
}

/* --- waits --- */

static uint64_t ns_now( int realtime )
{
    struct timespec ts;
    clock_gettime( realtime ? CLOCK_REALTIME : CLOCK_MONOTONIC, &ts );
    return (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec;
}

/* (v01.57) A wait that has slept for a second: is what it waits for there, or has it fallen out of the list?
 * Neither can be, with every wake-up in its place; if it is, the thread goes on instead of standing for good,
 * and the fast waits' line counts it ("healed"). The lock is held; 1: something was wrong. */
static int ns_look_again( struct ps4fs_wait *w )
{
    const uint32_t me = (uint32_t)(w - W) + 1;
    uint32_t i = H->head, n = 0;

    while (i && i != me && n++ < NS_WAITS) i = W[i - 1].next;
    if (i != me)
    {
        /* (v01.58) the slots' counts are made again from the list with it */
        for (i = 0; i < NS_SLOTS; i++) O[i].waits = O[i].waiter = 0;
        for (i = H->head, n = 0; i && n++ < NS_WAITS; i = W[i - 1].next)
        {
            for (uint32_t k = 0; k < W[i - 1].count; k++) ps4fs_count_in( O, W[i - 1].objs[k], i );
            if (W[i - 1].alert) ps4fs_count_in( O, W[i - 1].alert, i );
        }
        ps4fs_list_add( H, O, W, w );
        ns_try_meet( w );
    }
    else if (!ns_try_meet( w )) return 0;
    H->n_healed++;
    return 1;
}

static int ns_wait( struct ntsync_wait_args *args, int all )
{
    const uint32_t *ids = (const uint32_t *)(uintptr_t)args->objs;
    int realtime = args->flags & NTSYNC_WAIT_REALTIME;
    struct ps4fs_wait *w = NULL;
    uint32_t i, n, serial, slices = 0;
    uint64_t end = 0, left = ~(uint64_t)0;  /* (left: ~0: no end) */
    sigset_t old;

    if (args->count > NTSYNC_MAX_WAIT_COUNT) { errno = EINVAL; return -1; }

    /* (v01.13) a poll (Wine's timeout 0: args->pad, see dlls/ntdll/unix/sync.c) that nothing can meet now: no lock */
    if (args->pad == 1 && !all)
    {
        const struct ps4fs_obj *o;
        for (i = 0; i < args->count; i++)
            if (!(o = ns_get( ids[i] )) || ns_can_take( o, args->owner )) break;
        if (i == args->count && !(args->alert && (o = ns_get( args->alert )) && ns_can_take( o, args->owner )))
        {
            __sync_fetch_and_add( &H->n_quick, 1 );
            errno = ETIMEDOUT;
            return -1;
        }
    }

    for (;;)
    {
        ns_lock( &old );
        H->n_waits++;
        for (i = 0; i < args->count; i++)
            if (!ns_get( ids[i] )) { ns_unlock( &old ); errno = EINVAL; return -1; }

        for (n = 0; n < NS_WAITS; n++)
        {
            struct ps4fs_wait *c = &W[(H->next_wait + n) % NS_WAITS];
            if (c->used) continue;
            w = c;
            H->next_wait = (uint32_t)(c - W) + 1;
            break;
        }
        if (w) break;
        ns_unlock( &old );
        usleep( 1000 );  /* (2048 threads waiting at once: wait for a block) */
    }

    serial = w->serial + 1;
    memset( w, 0, offsetof( struct ps4fs_wait, serial ) );
    w->serial = serial;
    w->tid = args->owner;
    w->pid = my_pid;
    w->all = all && args->count > 1;
    w->count = args->count;
    w->alert = args->alert;
    memcpy( w->objs, ids, args->count * sizeof(*ids) );
    __asm__ volatile( "" ::: "memory" );  /* (used last: a process killed up to here leaves no half-filled block) */
    w->used = serial | 0x80000000u;  /* (v01.58: this wait's ticket) */

    /* met at once? (the list is touched only if not) */
    if (!ps4fs_take_for( O, w ))
    {
        if (args->pad == 1)
        {
            w->used = 0;
            ns_unlock( &old );
            errno = ETIMEDOUT;
            return -1;
        }
        ps4fs_list_add( H, O, W, w );
        H->n_slept++;
        ns_unlock( &old );

        /* (v01.58) the clock, a kernel call, once and not under the lock; pad 2: the timeout counts from now */
        if (args->pad == 2)
        {
            left = args->timeout;
            end = ns_now( 0 ) + left;
        }
        else if (args->timeout != ~(uint64_t)0)
        {
            const uint64_t now = ns_now( realtime );
            end = args->timeout;
            left = now < end ? end - now : 0;
        }

        while (!w->state && *(volatile unsigned int *)&w->serial == serial)
        {
            struct timespec ts = { 0, 200 * 1000000 };
            if (!left) break;
            if (left < 200 * 1000000ull) ts.tv_nsec = (long)left;
            if (umtx_wait( &w->state, 0, &ts ) == -ETIMEDOUT)
            {
                if (w->state) H->n_slices++;
                else if (++slices % 5 == 0)
                {
                    uint32_t healed;
                    ns_lock( &old );
                    n = w->serial == serial && !w->state && ns_look_again( w );
                    healed = H->n_healed;
                    ns_unlock( &old );
                    if (n)
                    {
                        static int told;
                        if (told++ < 4) fprintf( stderr, "wineps4: process %d: fast waits: thread %04x had missed a wake-up, "
                                                 "and goes on (%u in all)\n", my_pid, args->owner, healed );
                    }
                }
            }
            if (left != ~(uint64_t)0 && !w->state)
            {
                const uint64_t now = ns_now( args->pad == 2 ? 0 : realtime );
                left = now < end ? end - now : 0;
            }
        }
        /* (v01.58) met: the answer is there, and the block goes back without the lock, by its ticket: whoever
         * finds it gone (wineserver took it: this thread is ending) reads no answer */
        if (w->state && !H->plain)
        {
            __sync_synchronize();
            args->index = w->result;
            n = w->abandoned;
            if (!__sync_bool_compare_and_swap( &w->used, serial | 0x80000000u, 0 )) { errno = EINVAL; return -1; }
            if (n) { errno = EOWNERDEAD; return -1; }
            return 0;
        }
        ns_lock( &old );
        if (w->serial != serial)  /* wineserver took it: this thread is ending */
        {
            ns_unlock( &old );
            errno = EINVAL;
            return -1;
        }
        if (!w->state)  /* timed out: still in the list */
        {
            ns_list_remove( w );
            w->used = 0;
            ns_unlock( &old );
            errno = ETIMEDOUT;
            return -1;
        }
    }

    args->index = w->result;
    n = w->abandoned;
    w->used = 0;
    ns_unlock( &old );
    if (n) { errno = EOWNERDEAD; return -1; }
    return 0;
}

/* --- the driver's requests --- */

int ps4ns_ioctl( int fd, unsigned long request, void *arg )
{
    struct ps4fs_wakes wakes;
    struct ps4fs_obj *o;
    sigset_t old;
    int ret = 0, err = 0;

    if (!H) { errno = ENODEV; return -1; }
    wakes.count = 0;
    __sync_fetch_and_add( &H->n_ops, 1 );

    switch (request)
    {
    case NTSYNC_IOC_CREATE_SEM:
    {
        struct ntsync_sem_args *a = arg;
        if (a->count > a->max) { errno = EINVAL; return -1; }
        return ns_create( T_SEM, a->count, a->max );
    }
    case NTSYNC_IOC_CREATE_MUTEX:
    {
        struct ntsync_mutex_args *a = arg;
        if (!a->owner != !a->count) { errno = EINVAL; return -1; }
        return ns_create( T_MUTEX, a->count, a->owner );
    }
    case NTSYNC_IOC_CREATE_EVENT:
    {
        struct ntsync_event_args *a = arg;
        return ns_create( T_EVENT, !!a->signaled, !!a->manual );
    }
    case NTSYNC_IOC_WAIT_ANY:
        return ns_wait( arg, 0 );
    case NTSYNC_IOC_WAIT_ALL:
        return ns_wait( arg, 1 );
    case NTSYNC_IOC_EVENT_SET:
    case NTSYNC_IOC_EVENT_RESET:
        /* (v01.58) An event that is as the caller wants it already: nothing to change, and no one to wake (a wait
         * that a set event meets has been met by whoever set it), so no lock. The count above is the barrier that
         * puts what this thread wrote before it ahead of the look at the event. Not SetEvent on an auto-reset event:
         * it is set for a moment while another's SetEvent hands it to a waiter, and a second waiter would be left
         * asleep (tests/fastsync twice) */
        if (!H->plain && (o = ns_get( fd )) && o->type == T_EVENT)
        {
            const uint32_t want = request == NTSYNC_IOC_EVENT_SET, manual = o->b;
            const uint32_t now = *(volatile uint32_t *)&o->a;
            if (!now == !want && (!want || manual) && ns_get( fd ) == o)
            {
                *(uint32_t *)arg = now;
                __sync_fetch_and_add( &H->n_quick, 1 );
                return 0;
            }
        }
        break;
    }

    ns_lock( &old );
    if (!(o = ns_get( fd ))) { err = EBADF; goto done; }

    switch (request)
    {
    case NTSYNC_IOC_SEM_RELEASE:
    {
        uint32_t *count = arg, prev = o->a;
        if (o->type != T_SEM) { err = EINVAL; break; }
        if (o->a + *count < o->a || o->a + *count > o->b) { err = EOVERFLOW; break; }
        o->a += *count;
        *count = prev;
        ps4fs_wake_waiters( H, O, W, fd, &wakes );
        break;
    }
    case NTSYNC_IOC_SEM_READ:
    {
        struct ntsync_sem_args *a = arg;
        if (o->type != T_SEM) { err = EINVAL; break; }
        a->count = o->a;
        a->max = o->b;
        break;
    }
    case NTSYNC_IOC_MUTEX_UNLOCK:
    {
        struct ntsync_mutex_args *a = arg;
        if (o->type != T_MUTEX) { err = EINVAL; break; }
        if (!o->a || o->b != a->owner) { err = EPERM; break; }
        a->count = o->a;
        if (!--o->a)
        {
            o->b = 0;
            ps4fs_wake_waiters( H, O, W, fd, &wakes );
        }
        break;
    }
    case NTSYNC_IOC_MUTEX_KILL:
    {
        uint32_t *tid = arg;
        if (o->type != T_MUTEX) { err = EINVAL; break; }
        if (!o->a || o->b != *tid) { err = EPERM; break; }
        o->a = 0;
        o->b = 0;
        o->dead = 1;
        ps4fs_wake_waiters( H, O, W, fd, &wakes );
        break;
    }
    case NTSYNC_IOC_MUTEX_READ:
    {
        struct ntsync_mutex_args *a = arg;
        if (o->type != T_MUTEX) { err = EINVAL; break; }
        a->count = o->a;
        a->owner = o->b;
        if (o->dead) err = EOWNERDEAD;
        break;
    }
    case NTSYNC_IOC_EVENT_SET:
    case NTSYNC_IOC_EVENT_PULSE:
    {
        uint32_t *prev = arg;
        if (o->type != T_EVENT) { err = EINVAL; break; }
        *prev = o->a;
        o->a = 1;
        ps4fs_wake_waiters( H, O, W, fd, &wakes );
        if (request == NTSYNC_IOC_EVENT_PULSE) o->a = 0;
        break;
    }
    case NTSYNC_IOC_EVENT_RESET:
    {
        uint32_t *prev = arg;
        if (o->type != T_EVENT) { err = EINVAL; break; }
        *prev = o->a;
        o->a = 0;
        break;
    }
    case NTSYNC_IOC_EVENT_READ:
    {
        struct ntsync_event_args *a = arg;
        if (o->type != T_EVENT) { err = EINVAL; break; }
        a->manual = o->b;
        a->signaled = o->a;
        break;
    }
    default:
        err = ENOTTY;
        break;
    }

done:
    ns_unlock_wake( &old, &wakes );
    if (err) { errno = err; ret = -1; }
    return ret;
}

/* --- setting up --- */

static int ns_map( int fd, int fresh )
{
    void *p = mmap( NULL, NS_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0 );

    if (p == MAP_FAILED)
    {
        fprintf( stderr, "wineps4: fast waits: mapping the table (%zu KiB) failed: %s\n", NS_SIZE >> 10, strerror( errno ));
        return -1;
    }
    H = p;
    O = (struct ps4fs_obj *)(H + 1);
    W = (struct ps4fs_wait *)(O + NS_SLOTS);
    my_pid = getpid();
    if (fresh)
    {
        memset( p, 0, NS_SIZE );
        const char *env = getenv( "WINEPS4_SYNC_WALK" );
        H->magic = NS_MAGIC;
        H->server_pid = my_pid;
        H->plain = env && !strcmp( env, "1" );  /* (v01.58) */
    }
    else if (H->magic != NS_MAGIC)
    {
        fprintf( stderr, "wineps4: fast waits: the table wineserver sent isn't one (%#x)\n", H->magic );
        munmap( p, NS_SIZE );
        H = NULL;
        return -1;
    }
    return 0;
}

/* wineserver (in the desktop): the table, made once; its descriptor goes to each process (init_first_thread) */
int ps4ns_device_fd( void )
{
    const char *env;
    int fd;

    if (device_fd != -2) return device_fd;
    device_fd = -1;
    env = getenv( "WINEPS4_FAST_SYNC" );
    if (env && !strcmp( env, "0" ))
    {
        fprintf( stderr, "wineps4: fast waits: off (Settings); every wait goes through wineserver\n" );
        return -1;
    }
    if ((fd = ps4_anon_shm( NS_SIZE )) < 0)
    {
        fprintf( stderr, "wineps4: fast waits: no shared memory for the table: %s\n", strerror( errno ));
        return -1;
    }
    if (ns_map( fd, 1 ))
    {
        close( fd );
        return -1;
    }
    fprintf( stderr, "wineps4: fast waits: on: events, mutexes and semaphores in shared memory (%zu KiB: %u objects, %u waits at once)\n",
             NS_SIZE >> 10, NS_SLOTS - 1, NS_WAITS );
    return device_fd = fd;
}

/* a process: the table wineserver sent */
int ps4ns_attach( int fd )
{
    if (H) return 0;  /* (the desktop's own: wineserver made it here) */
    return ns_map( fd, 0 );
}

/* (v01.14) wow64.dll (dlls/wow64/sync.c, through NtQueryInformationProcess): where the table is, for its
 * 32-bit fast path. Settings > Fast waits for 32-bit programs (WINEPS4_FAST_SYNC_32=0: off; also off while
 * signals are blocked, WINEPS4_SYNC_SIGMASK=1: Windows code can't block them cheaply) */
int ps4ns_pe_info( struct ps4fs_info *info )
{
    const char *env = getenv( "WINEPS4_FAST_SYNC_32" );

    memset( info, 0, sizeof(*info) );
    if (!H || ns_mask_on() || (env && !strcmp( env, "0" ))) return 0;
    info->head = H;
    info->objs = O;
    info->waits = W;
    info->pid = my_pid;
    /* (v01.17) Settings > Fast timer / Fast yields for 32-bit programs (WINEPS4_FAST_QPC=0, WINEPS4_FAST_YIELD=0: off) */
    env = getenv( "WINEPS4_FAST_QPC" );
    info->tsc_mul = !(env && !strcmp( env, "0" ));  /* (dlls/ntdll/unix/sync.c sets its value) */
    env = getenv( "WINEPS4_FAST_YIELD" );
    info->yield = !(env && !strcmp( env, "0" ));
    return 1;
}

uint64_t sceKernelGetTscFrequency( void );

unsigned long long ps4ns_tsc_frequency( void )
{
    return sceKernelGetTscFrequency();
}

int ps4ns_stats( char *buf, int size )
{
    int len;

    if (!H) return snprintf( buf, size, "fast waits off" );
    len = snprintf( buf, size, "fast waits: %u calls, %u waits (%u slept, %u woken by another, %u looked at for it%s, "
                    "%u woke by their own 200 ms; %u polls, sets and resets answered without the lock), %u objects in use%s; signals %s; "
                    "%u calls of 32-bit programs served in their own code (%u polls without the lock), "
                    "%u timer reads and %u yields of theirs without crossing",
                    H->n_ops, H->n_waits, H->n_slept, H->n_woken, H->n_walked, H->plain ? " (all, as before)" : "", H->n_slices, H->n_quick, H->used,
                    H->n_full ? " (the table was FULL)" : "", ns_mask == 1 ? "blocked" : "deferred",
                    H->n_pe, H->n_pe_quick, H->n_pe_qpc, H->n_pe_yield );
    if ((H->n_healed || H->n_broken) && len >= 0 && len < size)
        len += snprintf( buf + len, size - len, "; %u lost wake-ups healed, %u times the table's lock taken from a "
                         "process that died holding it", H->n_healed, H->n_broken );
    H->n_quick = H->n_pe = H->n_pe_quick = H->n_pe_qpc = H->n_pe_yield = 0;
    H->n_ops = H->n_waits = H->n_slept = H->n_woken = H->n_walked = H->n_slices = 0;
    return len;
}
