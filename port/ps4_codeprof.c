/* Settings > Diagnostics > Code profile (WINEPS4_CODE_PROFILE=1): where a program's threads spend their CPU
 * time. The kernel's profiling timer (ITIMER_PROF) sends SIGPROF to the thread that used the time; the handler
 * keeps the address it interrupted (and whether that was 32-bit code: a WoW64 program's own code and its 32-bit
 * DLLs, DXVK's d3d9.dll among them) in a ring, nothing more: it may run on a 32-bit thread whose %fs is the
 * 32-bit TEB, so no C library, no TLS, no stack protector. Every 10 s a thread of its own writes to wine.log
 * the busiest threads and, for each, the 4 KiB pages of code they ran most: 32-bit addresses fall in the
 * modules +loaddll lists (Wine debug messages), 64-bit ones in wineps4.bin (its base is in the first line)
 * or the PS4's libraries. Wine's own signals (SIGUSR1 and the faults) are untouched. Local processes only. */

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <sys/ucontext.h>
#include <unistd.h>

int ps4_raw_sigaction( int sig, const struct sigaction *act, struct sigaction *old );
void ps4_thread_name( const char *name );

#define RING 65536
struct sample { uint64_t rip; uint32_t tid; uint32_t bits32; };
static struct sample ring[RING];
static volatile uint64_t ring_next;

#if defined(__has_attribute)
# if __has_attribute(no_stack_protector)
#  define NO_SSP __attribute__((no_stack_protector))
# endif
#endif
#ifndef NO_SSP
# define NO_SSP
#endif

static NO_SSP long raw_thr_self( void )
{
    long id = 0, ret;
    __asm__ volatile( "syscall" : "=a" (ret) : "a" (432 /* SYS_thr_self */), "D" (&id)
                      : "rcx", "rdx", "r8", "r9", "r10", "r11", "memory", "cc" );
    (void)ret;
    return id;
}

static NO_SSP void on_prof( int sig, siginfo_t *info, void *context )
{
    const ucontext_t *uc = context;
    const uint64_t i = __atomic_fetch_add( &ring_next, 1, __ATOMIC_RELAXED ) % RING;

    (void)sig; (void)info;
    ring[i].rip = (uint64_t)uc->uc_mcontext.mc_rip;
    ring[i].bits32 = (uc->uc_mcontext.mc_cs & 0xffff) != 0x43;  /* (the PS4's 64-bit user code selector is 0x43, not Linux's 0x33: anything else is WoW64's 32-bit code) */
    ring[i].tid = (uint32_t)raw_thr_self();
}

#define PAGES 8192
#define THREADS 128
struct page_count { uint64_t key; uint32_t tid; uint32_t count; };
struct thread_count { uint32_t tid; uint32_t count, bits32; };
static struct page_count pages[PAGES];
static struct thread_count threads[THREADS];

static void count( const struct sample *s )
{
    const uint64_t key = (s->rip & ~0xfffull) | s->bits32;
    unsigned int h = (unsigned int)((key >> 12) * 2654435761u ^ s->tid * 40503u) % PAGES, n, t;

    for (n = 0; n < PAGES; n++, h = (h + 1) % PAGES)
    {
        if (!pages[h].count) { pages[h].key = key; pages[h].tid = s->tid; pages[h].count = 1; break; }
        if (pages[h].key == key && pages[h].tid == s->tid) { pages[h].count++; break; }
    }
    for (t = 0; t < THREADS; t++)
    {
        if (!threads[t].count) { threads[t].tid = s->tid; threads[t].count = 1; threads[t].bits32 = s->bits32; return; }
        if (threads[t].tid == s->tid) { threads[t].count++; threads[t].bits32 += s->bits32; return; }
    }
}

static int by_count( const void *a, const void *b )
{
    const struct thread_count *x = a, *y = b;
    return (int)y->count - (int)x->count;
}

static void *report_thread( void *arg )
{
    const char *program = arg;
    uint64_t read = 0;
    sigset_t all;

    sigfillset( &all );
    pthread_sigmask( SIG_BLOCK, &all, NULL );
    ps4_thread_name( "code profile" );
    for (;;)
    {
        uint64_t next, total, i;
        unsigned int t, n;

        sleep( 10 );
        next = __atomic_load_n( &ring_next, __ATOMIC_ACQUIRE );
        if (next - read > RING) read = next - RING;
        total = next - read;
        memset( pages, 0, sizeof(pages) );
        memset( threads, 0, sizeof(threads) );
        for (i = read; i < next; i++) count( &ring[i % RING] );
        read = next;
        fprintf( stderr, "wineps4: code profile of %s, the last 10 s: %llu samples\n", program,
                 (unsigned long long)total );
        if (!total) continue;
        qsort( threads, THREADS, sizeof(threads[0]), by_count );
        for (t = 0; t < 4 && threads[t].count; t++)
        {
            struct page_count top[12];
            unsigned int shown = 0, other = threads[t].count;

            memset( top, 0, sizeof(top) );
            for (n = 0; n < PAGES; n++)
            {
                unsigned int k;
                if (!pages[n].count || pages[n].tid != threads[t].tid) continue;
                for (k = 0; k < 12; k++)
                {
                    if (pages[n].count > top[k].count)
                    {
                        memmove( &top[k + 1], &top[k], (11 - k) * sizeof(top[0]) );
                        top[k] = pages[n];
                        break;
                    }
                }
            }
            fprintf( stderr, "wineps4:   thread %u: %u samples (%u%% of them), %u%% in 32-bit code; its pages:",
                     threads[t].tid, threads[t].count, (unsigned int)(threads[t].count * 100 / total),
                     threads[t].bits32 * 100 / threads[t].count );
            for (n = 0; n < 12 && top[n].count; n++, shown++)
            {
                other -= top[n].count;
                fprintf( stderr, " %s%llx %u%%", (top[n].key & 1) ? "" : "64:",
                         (unsigned long long)(top[n].key & ~0xfffull), top[n].count * 100 / threads[t].count );
            }
            fprintf( stderr, "; the rest %u%%\n", other * 100 / threads[t].count );
        }
    }
    return NULL;
}

void ps4_code_profile_start( const char *program )
{
    const char *setting = getenv( "WINEPS4_CODE_PROFILE" );
    static char name[64];
    struct sigaction sa;
    struct itimerval timer;
    pthread_t thread;
    int ret;

    if (!setting || strcmp( setting, "1" )) return;
    snprintf( name, sizeof(name), "%s", program );
    memset( &sa, 0, sizeof(sa) );
    sa.sa_sigaction = on_prof;
    sa.sa_flags = SA_SIGINFO | SA_RESTART | SA_ONSTACK;
    sigemptyset( &sa.sa_mask );
    if (ps4_raw_sigaction( SIGPROF, &sa, NULL ))
    {
        fprintf( stderr, "wineps4: code profile of %s: no SIGPROF handler (%d)\n", name, errno );
        return;
    }
    if (pthread_create( &thread, NULL, report_thread, name )) return;
    pthread_detach( thread );
    timer.it_interval.tv_sec = timer.it_value.tv_sec = 0;
    timer.it_interval.tv_usec = timer.it_value.tv_usec = 1000;
    ret = setitimer( ITIMER_PROF, &timer, NULL );
    fprintf( stderr, "wineps4: code profile of %s: the profiling timer %s (%d); ps4_code_profile_start at %p "
             "(wineps4.bin's base = that minus its offset in the ELF)\n", name, ret ? "refused" : "on",
             ret ? errno : 0, (void *)ps4_code_profile_start );
}
