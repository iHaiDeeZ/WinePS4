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
 *   takes for the blocks that wait on it what they wait for (as the driver does) and wakes them.
 * - A sleeping waiter wakes every 200 ms by itself too: a lost wake-up costs time, not a hang.
 * - Objects are numbers: PS4NS_ID_BASE | generation << 15 | slot. wineserver frees an object when its last
 *   handle goes; a number of a freed slot no longer matches (its generation moved on).
 *
 * Settings > Fast waits (WINEPS4_FAST_SYNC=0: off, every wait through wineserver as before). */

#include <errno.h>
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

#define NS_SLOTS       32768        /* objects (slot 0 unused) */
#define NS_SLOT_BITS   15
#define NS_GEN_MASK    0x1fff       /* 13 bits: the id fits wineserver's reply (port of get_inproc_sync_fd) */
#define NS_WAITS       2048         /* wait blocks: threads waiting at once */
#define NS_MAGIC       0x4e53594e

enum { T_FREE, T_SEM, T_MUTEX, T_EVENT };

struct ns_obj
{
    uint32_t type;
    uint32_t gen;
    uint32_t a;       /* sem: count; mutex: count; event: signaled */
    uint32_t b;       /* sem: max; mutex: owner; event: manual */
    uint32_t dead;    /* mutex: its owner died holding it */
    uint32_t pad[3];
};

struct ns_wait
{
    volatile uint32_t state;   /* 0: waiting; 1: done (result set, out of the list) */
    uint32_t used;
    uint32_t next, prev;       /* the list of waiting blocks (index + 1; 0: none) */
    uint32_t tid;
    int32_t  pid;
    uint32_t all;
    uint32_t count;
    uint32_t alert;            /* 0: none */
    uint32_t result;           /* the index met (count: the alert) */
    uint32_t abandoned;
    uint32_t pad;
    uint32_t objs[NTSYNC_MAX_WAIT_COUNT];
};

struct ns_head
{
    uint32_t magic;
    volatile uint32_t lock;     /* 0 free, 1 held, 2 held and wanted */
    volatile int32_t lock_pid;
    uint32_t next_slot;         /* where the search for a free slot starts */
    uint32_t used;              /* objects in use */
    uint32_t head, tail;        /* the list of waiting blocks */
    uint32_t next_wait;
    /* counts for the request profile (since the last report) */
    uint32_t n_ops, n_waits, n_slept, n_woken, n_slices, n_full, n_quick;
    uint32_t pad[1024 - 16];
};

#define NS_SIZE  (sizeof(struct ns_head) + NS_SLOTS * sizeof(struct ns_obj) + NS_WAITS * sizeof(struct ns_wait))

static struct ns_head *H;
static struct ns_obj *O;
static struct ns_wait *W;
static int device_fd = -2;
static int my_pid;

/* --- the kernel's _umtx_op on a shared word (not _PRIVATE: across processes) --- */

static long ns_syscall5( long number, long a, long b, long c, long d, long e )
{
    register long r10 __asm__( "r10" ) = d;
    register long r8 __asm__( "r8" ) = e;
    long ret;
    unsigned char failed;

    __asm__ volatile( "syscall\n\tsetc %1"
                      : "=a" (ret), "=qm" (failed), "+r" (r10), "+r" (r8)
                      : "a" (number), "D" (a), "S" (b), "d" (c)
                      : "rcx", "r9", "r11", "memory", "cc" );
    if (failed)
    {
        errno = (int)ret;
        return -1;
    }
    return ret;
}

#define SYS_umtx_op         454
#define UMTX_OP_WAKE        3
#define UMTX_OP_WAIT_UINT   11

static int umtx_wait( volatile uint32_t *addr, uint32_t val, const struct timespec *rel )
{
    return (int)ns_syscall5( SYS_umtx_op, (long)addr, UMTX_OP_WAIT_UINT, val, 0, (long)rel );
}

static void umtx_wake( volatile uint32_t *addr, int count )
{
    ns_syscall5( SYS_umtx_op, (long)addr, UMTX_OP_WAKE, count, 0, 0 );
}

/* --- the table's lock --- */

/* (v01.13) While a thread holds the table's lock, Wine's signal handlers that could come back to it (SIGUSR1:
 * suspend and system APCs, SIGQUIT: the thread's end, SIGINT) wait: ps4ns_defer_signal (dlls/ntdll/unix/
 * signal_x86_64.c) notes the signal and returns, and the unlock sends it again to the thread. Two system calls
 * an operation fewer than blocking signals (v01.09-v01.12); WINEPS4_SYNC_SIGMASK=1: blocked as before. */
static __thread volatile int ns_held;
static __thread volatile uint32_t ns_deferred;
static int ns_mask = -1;


int ps4ns_defer_signal( int sig )
{
    if (!ns_held || sig <= 0 || sig >= 32) return 0;
    ns_deferred |= 1u << sig;
    return 1;
}

static void ns_lock( sigset_t *old )
{
    sigset_t all;
    unsigned int i, slept = 0;

    if (ns_mask < 0)
    {
        const char *env = getenv( "WINEPS4_SYNC_SIGMASK" );
        ns_mask = env && !strcmp( env, "1" );
    }
    if (ns_mask)
    {
        sigfillset( &all );
        pthread_sigmask( SIG_BLOCK, &all, old );
    }
    ns_held = 1;
    __asm__ volatile( "" ::: "memory" );
    if (__sync_bool_compare_and_swap( &H->lock, 0, 1 )) goto got;
    for (i = 0; i < 100; i++)
    {
        __builtin_ia32_pause();
        if (!H->lock && __sync_bool_compare_and_swap( &H->lock, 0, 1 )) goto got;
    }
    while (__sync_lock_test_and_set( &H->lock, 2 ))
    {
        struct timespec ts = { 0, 20 * 1000000 };
        umtx_wait( &H->lock, 2, &ts );
        if (++slept == 100)  /* 2 s: has its holder died? */
        {
            int pid = H->lock_pid;
            slept = 0;
            if (pid && pid != my_pid && kill( pid, 0 ) == -1 && errno == ESRCH)
            {
                fprintf( stderr, "wineps4: fast waits: process %d died holding the table's lock; freed\n", pid );
                __sync_lock_test_and_set( &H->lock, 0 );
            }
        }
    }
got:
    H->lock_pid = my_pid;
}

static void ns_unlock( const sigset_t *old )
{
    H->lock_pid = 0;
    if (__sync_lock_test_and_set( &H->lock, 0 ) == 2) umtx_wake( &H->lock, 1 );
    __asm__ volatile( "" ::: "memory" );
    ns_held = 0;
    __asm__ volatile( "" ::: "memory" );
    if (ns_mask)
        pthread_sigmask( SIG_SETMASK, old, NULL );
    else if (ns_deferred)
    {
        uint32_t sigs = ns_deferred;
        int sig;
        ns_deferred = 0;
        for (sig = 1; sig < 32; sig++)
            if (sigs & (1u << sig)) pthread_kill( pthread_self(), sig );
    }
}

/* --- objects --- */

static struct ns_obj *ns_get( uint32_t id )
{
    uint32_t slot = id & ((1u << NS_SLOT_BITS) - 1);

    if ((id & ~0x3fffffffu) != PS4NS_ID_BASE || !slot || slot >= NS_SLOTS) return NULL;
    if (O[slot].type == T_FREE || O[slot].gen != ((id >> NS_SLOT_BITS) & NS_GEN_MASK)) return NULL;
    return &O[slot];
}

static int ns_can_take( const struct ns_obj *o, uint32_t tid )
{
    switch (o->type)
    {
    case T_SEM:   return o->a > 0;
    case T_MUTEX: return o->a == 0 || o->b == tid;
    case T_EVENT: return o->a != 0;
    }
    return 0;
}

/* returns 1 if the mutex had been abandoned */
static int ns_take( struct ns_obj *o, uint32_t tid )
{
    int abandoned = 0;

    switch (o->type)
    {
    case T_SEM:
        o->a--;
        break;
    case T_MUTEX:
        o->a++;
        o->b = tid;
        if (o->dead) { o->dead = 0; abandoned = 1; }
        break;
    case T_EVENT:
        if (!o->b) o->a = 0;
        break;
    }
    return abandoned;
}

static void ns_list_remove( struct ns_wait *w )
{
    if (w->prev) W[w->prev - 1].next = w->next; else H->head = w->next;
    if (w->next) W[w->next - 1].prev = w->prev; else H->tail = w->prev;
    w->next = w->prev = 0;
}

/* tries to meet a waiting block now (the lock held); 1: met, out of the list (and woken if another's) */
static int ns_try_meet( struct ns_wait *w, int wake )
{
    struct ns_obj *o;
    uint32_t i;

    if (w->all)
    {
        for (i = 0; i < w->count; i++)
            if (!(o = ns_get( w->objs[i] )) || !ns_can_take( o, w->tid )) break;
        if (i == w->count)
        {
            w->abandoned = 0;
            for (i = 0; i < w->count; i++) w->abandoned |= ns_take( ns_get( w->objs[i] ), w->tid );
            w->result = 0;
            goto met;
        }
    }
    else
    {
        for (i = 0; i < w->count; i++)
        {
            if ((o = ns_get( w->objs[i] )) && ns_can_take( o, w->tid ))
            {
                w->abandoned = ns_take( o, w->tid );
                w->result = i;
                goto met;
            }
        }
    }
    if (w->alert && (o = ns_get( w->alert )) && ns_can_take( o, w->tid ))
    {
        ns_take( o, w->tid );
        w->abandoned = 0;
        w->result = w->count;
        goto met;
    }
    return 0;

met:
    ns_list_remove( w );
    __sync_synchronize();
    w->state = 1;
    if (wake)
    {
        umtx_wake( &w->state, 1 );
        H->n_woken++;
    }
    return 1;
}

static int ns_waits_on( const struct ns_wait *w, uint32_t id )
{
    uint32_t i;
    if (w->alert == id) return 1;
    for (i = 0; i < w->count; i++) if (w->objs[i] == id) return 1;
    return 0;
}

/* an object may be takeable now: meet the blocks that wait on it, first come first (the lock held) */
static void ns_wake( uint32_t id )
{
    uint32_t i = H->head;

    while (i)
    {
        struct ns_wait *w = &W[i - 1];
        uint32_t next = w->next;
        struct ns_obj *o;

        if (ns_waits_on( w, id ))
        {
            ns_try_meet( w, 1 );
            /* nothing left to take? (a mutex now held may still be taken by its owner's other waits) */
            if (!(o = ns_get( id ))) break;
            if (o->type != T_MUTEX && !o->a) break;
        }
        i = next;
    }
}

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
    struct ns_obj *o;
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
        struct ns_wait *w = &W[i];
        if (!w->used || w->tid != tid || w->state) continue;
        ns_list_remove( w );
        w->state = 1;
        w->result = ~0u;
        w->used = 0;
    }
    ns_unlock( &old );
}

/* --- waits --- */

static uint64_t ns_now( int realtime )
{
    struct timespec ts;
    clock_gettime( realtime ? CLOCK_REALTIME : CLOCK_MONOTONIC, &ts );
    return (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec;
}

static int ns_wait( struct ntsync_wait_args *args, int all )
{
    const uint32_t *ids = (const uint32_t *)(uintptr_t)args->objs;
    int realtime = args->flags & NTSYNC_WAIT_REALTIME;
    struct ns_wait *w = NULL;
    uint32_t i, n;
    sigset_t old;

    if (args->count > NTSYNC_MAX_WAIT_COUNT) { errno = EINVAL; return -1; }

    /* (v01.13) a poll (Wine's timeout 0: args->pad, see dlls/ntdll/unix/sync.c) that nothing can meet now: no lock */
    if (args->pad == 1 && !all)
    {
        const struct ns_obj *o;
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
            struct ns_wait *c = &W[(H->next_wait + n) % NS_WAITS];
            if (c->used) continue;
            w = c;
            H->next_wait = (uint32_t)(c - W) + 1;
            break;
        }
        if (w) break;
        ns_unlock( &old );
        usleep( 1000 );  /* (2048 threads waiting at once: wait for a block) */
    }

    memset( w, 0, sizeof(*w) );
    w->used = 1;
    w->tid = args->owner;
    w->pid = my_pid;
    w->all = all && args->count > 1;
    w->count = args->count;
    w->alert = args->alert;
    memcpy( w->objs, ids, args->count * sizeof(*ids) );

    /* met at once? (the list is touched only if not) */
    w->prev = H->tail;
    w->next = 0;
    if (H->tail) W[H->tail - 1].next = (uint32_t)(w - W) + 1; else H->head = (uint32_t)(w - W) + 1;
    H->tail = (uint32_t)(w - W) + 1;
    if (!ns_try_meet( w, 0 ))
    {
        if (args->pad == 1 || (args->timeout != ~(uint64_t)0 && ns_now( realtime ) >= args->timeout))
        {
            ns_list_remove( w );
            w->used = 0;
            ns_unlock( &old );
            errno = ETIMEDOUT;
            return -1;
        }
        H->n_slept++;
        ns_unlock( &old );

        while (!w->state)
        {
            struct timespec ts = { 0, 200 * 1000000 };
            if (args->timeout != ~(uint64_t)0)
            {
                uint64_t now = ns_now( realtime );
                if (now >= args->timeout) break;
                if (args->timeout - now < 200 * 1000000ull)
                {
                    ts.tv_sec = 0;
                    ts.tv_nsec = (long)(args->timeout - now);
                }
            }
            if (umtx_wait( &w->state, 0, &ts ) == -1 && errno == ETIMEDOUT && w->state) H->n_slices++;
        }
        ns_lock( &old );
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
    if (args->index == ~0u) { errno = EINVAL; return -1; }
    if (n) { errno = EOWNERDEAD; return -1; }
    return 0;
}

/* --- the driver's requests --- */

int ps4ns_ioctl( int fd, unsigned long request, void *arg )
{
    struct ns_obj *o;
    sigset_t old;
    int ret = 0, err = 0;

    if (!H) { errno = ENODEV; return -1; }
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
        ns_wake( fd );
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
            ns_wake( fd );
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
        ns_wake( fd );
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
        ns_wake( fd );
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
    ns_unlock( &old );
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
    O = (struct ns_obj *)(H + 1);
    W = (struct ns_wait *)(O + NS_SLOTS);
    my_pid = getpid();
    if (fresh)
    {
        memset( p, 0, NS_SIZE );
        H->magic = NS_MAGIC;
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

int ps4ns_stats( char *buf, int size )
{
    int len;

    if (!H) return snprintf( buf, size, "fast waits off" );
    len = snprintf( buf, size, "fast waits: %u calls, %u waits (%u slept, %u woken by another, %u woke by their own 200 ms; "
                    "%u polls answered without the lock), %u objects in use%s; signals %s",
                    H->n_ops, H->n_waits, H->n_slept, H->n_woken, H->n_slices, H->n_quick, H->used,
                    H->n_full ? " (the table was FULL)" : "", ns_mask == 1 ? "blocked" : "deferred" );
    H->n_quick = 0;
    H->n_ops = H->n_waits = H->n_slept = H->n_woken = H->n_slices = 0;
    return len;
}
