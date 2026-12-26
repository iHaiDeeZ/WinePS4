/* Settings > Diagnostics > Code profile (WINEPS4_CODE_PROFILE=1): where a program's threads spend their CPU
 * time. The kernel's profiling timer (ITIMER_PROF) sends SIGPROF to the thread that used the time; the handler
 * keeps the address it interrupted (and whether that was 32-bit code: a WoW64 program's own code and its 32-bit
 * DLLs, DXVK's d3d9.dll among them) in a ring, nothing more: it may run on a 32-bit thread whose %fs is the
 * 32-bit TEB, so no C library, no TLS, no stack protector. Every 10 s a thread of its own writes to wine.log
 * the busiest threads and, for each, the 4 KiB pages of code they ran most: 32-bit addresses fall in the
 * modules +loaddll lists (Wine debug messages), 64-bit ones in wineps4.bin (its base is in the first line)
 * or the PS4's libraries. Wine's own signals (SIGUSR1 and the faults) are untouched. Local processes only.
 * The frame rate report (ps4_framereport.c) takes its samples from here too, at its own slower pace. */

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

#include "include/ps4_framereport.h"

int ps4_raw_sigaction( int sig, const struct sigaction *act, struct sigaction *old );
void ps4_thread_name( const char *name );

#define RING 65536
#define sample ps4_code_sample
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

#ifndef PS4_FRAME_REPORT_PC
#define SYS_RIP(uc)    ((uc)->uc_mcontext.mc_rip)
#define SYS_BITS32(uc) (((uc)->uc_mcontext.mc_cs & 0xffff) != 0x43)  /* (the PS4's 64-bit user code selector is 0x43, not Linux's 0x33: anything else is WoW64's 32-bit code) */
static NO_SSP long raw_thr_self( void )
{
    long id = 0, ret;
    __asm__ volatile( "syscall" : "=a" (ret) : "a" (432 /* SYS_thr_self */), "D" (&id)
                      : "rcx", "rdx", "r8", "r9", "r10", "r11", "memory", "cc" );
    (void)ret;
    return id;
}
#else  /* (tests: the same on a PC's Linux) */
#define SYS_RIP(uc)    ((uc)->uc_mcontext.gregs[REG_RIP])
#define SYS_BITS32(uc) (((uc)->uc_mcontext.gregs[REG_CSGSFS] & 0xffff) != 0x33)
static NO_SSP long raw_thr_self( void )
{
    long ret;
    __asm__ volatile( "syscall" : "=a" (ret) : "a" (186 /* gettid */) : "rcx", "r11", "memory", "cc" );
    return ret;
}
#endif

/* Was the thread in the kernel? The timer's signal waits until the thread returns from there, so the address is
 * the one behind its syscall instruction, or that instruction's own when the call starts again. 0: no; else the
 * system call's number, from the "mov $number,%eax" before it (0xffff: none seen). Reads the page the thread
 * runs in, nothing else. (A page fault's time counts for the code that touched the page.) */
NO_SSP unsigned int ps4_code_in_kernel( const unsigned char *rip )
{
    const unsigned char *page = (const unsigned char *)((uintptr_t)rip & ~(uintptr_t)0xfff), *p;
    int i;

    if (rip - page >= 2 && rip[-2] == 0x0f && rip[-1] == 0x05) p = rip - 2;
    else if (rip - page <= 0xffe && rip[0] == 0x0f && rip[1] == 0x05) p = rip;
    else return 0;
    for (i = 5; i <= 32 && p - i >= page; i++)
    {
        const unsigned char *m = p - i;
        /* mov $imm32,%eax; mov $imm32,%rax (its last five bytes: c0 and the number) */
        if ((m[0] == 0xb8 || (m[0] == 0xc0 && i <= 30 && m - page >= 1 && m[-1] == 0xc7)) && !m[3] && !m[4] && m[2] < 4 && (m[1] | m[2]))
            return m[1] | m[2] << 8;
    }
    return 0xffff;
}

static NO_SSP void on_prof( int sig, siginfo_t *info, void *context )
{
    const ucontext_t *uc = context;
    const uint64_t i = __atomic_fetch_add( &ring_next, 1, __ATOMIC_RELAXED ) % RING;

    (void)sig; (void)info;
    ring[i].rip = (uint64_t)SYS_RIP( uc );
    ring[i].bits32 = SYS_BITS32( uc );
    ring[i].call = ring[i].bits32 ? 0 : (uint16_t)ps4_code_in_kernel( (const unsigned char *)ring[i].rip );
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

/* the profiling timer, a sample every usec of the program's CPU time (the shorter one when two ask): 0, or the
 * error (negative: the signal's handler, else the timer) */
int ps4_code_samples_start( unsigned int usec )
{
    static unsigned int now;
    struct sigaction sa;
    struct itimerval timer;

    if (now && now <= usec) return 0;
    memset( &sa, 0, sizeof(sa) );
    sa.sa_sigaction = on_prof;
    sa.sa_flags = SA_SIGINFO | SA_RESTART | SA_ONSTACK;
    sigemptyset( &sa.sa_mask );
    if (ps4_raw_sigaction( SIGPROF, &sa, NULL )) return -errno;
    timer.it_interval.tv_sec = timer.it_value.tv_sec = 0;
    timer.it_interval.tv_usec = timer.it_value.tv_usec = usec;
    if (setitimer( ITIMER_PROF, &timer, NULL )) return errno;
    now = usec;
    return 0;
}

/* the samples since *cursor (0: from the ring's oldest), at most max; those the ring lost are skipped */
unsigned int ps4_code_samples_next( uint64_t *cursor, struct ps4_code_sample *out, unsigned int max )
{
    const uint64_t next = __atomic_load_n( &ring_next, __ATOMIC_ACQUIRE );
    unsigned int n = 0;

    if (next - *cursor > RING) *cursor = next - RING;
    for (; *cursor < next && n < max; ++*cursor) out[n++] = ring[*cursor % RING];
    return n;
}

void ps4_code_profile_start( const char *program )
{
    const char *setting = getenv( "WINEPS4_CODE_PROFILE" );
    static char name[64];
    pthread_t thread;
    int ret;

    if (!setting || strcmp( setting, "1" )) return;
    snprintf( name, sizeof(name), "%s", program );
    if ((ret = ps4_code_samples_start( 1000 )) < 0)
    {
        fprintf( stderr, "wineps4: code profile of %s: no SIGPROF handler (%d)\n", name, -ret );
        return;
    }
    if (pthread_create( &thread, NULL, report_thread, name )) return;
    pthread_detach( thread );
    fprintf( stderr, "wineps4: code profile of %s: the profiling timer %s (%d); ps4_code_profile_start at %p "
             "(wineps4.bin's base = that minus its offset in the ELF)\n", name, ret ? "refused" : "on",
             ret, (void *)ps4_code_profile_start );
}
