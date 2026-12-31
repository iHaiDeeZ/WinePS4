/* Settings > Diagnostics > Frame rate report (WINEPS4_FRAME_REPORT=1): what a frame of the program in front costs, on
 * which threads and where, every 10 s in wine.log, so that one run says what holds the frame rate:
 *
 *   wineps4: frame report 7 of Game.exe (pid 242): 10.0 s, 351 frames, 35.1 a second, 28.49 ms a frame, ...
 *   wineps4: fr242.7 t 137218 wineps4.bin, main: cpu 23.10 ready 0.50 wait 4.89 (uwait 4.50, select 0.39)
 *   wineps4: fr242.7 x 137218: 145.2 crossings 5.10 ms: NtWaitForAlertByThreadId 12.3 3.10, unix+1a2b30 40.0 0.61, ...
 *   wineps4: fr242.7 s 137218: 812 samples: game 71.2 dxvk 2.1 wine 9.0 unix 10.2 kernel 7.0 other 0.5
 *   wineps4: fr242.7 c 137218: exe+1a2b3c0 3.1, d3d11+44f10 1.2, sys454 0.9, ...
 *   wineps4: fr242.12 r 137218: 11 6.2, 43 4.0, ...      (every sixth block, of the last six together)
 *   wineps4: fr242.12 m 137218: exe+1a2b3c0 2.94, exe+11b2fa0 1.07, ...
 *
 * t: the 6 busiest threads, in ms a frame: CPU time (the kernel's count, exact), ready with no core, and the rest, by
 * what the thread slept in (the kernel's looks, 4 a second and more: a few percent of a frame off). x, s and c: the
 * busiest two, one of them always the main thread. x: crossings into Wine's Unix side a frame and the ms in them, waits
 * included: a syscall by its name, a Unix function by its place. s: where its CPU time went, in percent: the game's code
 * (its own DLLs too), DXVK (VKD3D-Proton), Wine's Windows DLLs, Wine's Unix side (the driver too), the kernel. c: the 25
 * places with the most, in percent: a module and the function there (from its exception table; "~": a small function
 * without an entry, by the gap it is in), the kernel by the system call's number. "exe" is the program, "unix" wineps4.bin
 * from __text_start ("~": the C library's code, which has no bounds, by the place itself): scripts/frame-report.py names
 * those with the build's ELF, and makes the table over time.
 * m and r: a game engine's time is spread over so many functions that 25 places show little of it. So once a minute the
 * main thread's places again, about 100 of them, and its shares by the megabyte (hex) of the program they are in (what
 * was built together lies together: an engine's parts).
 *
 * Little of it is new work: the samples are Code profile's (ps4_codeprof.c, one every ~11 ms of the program's CPU
 * time, not 1), the looks the starvation guard's (ps4-kit), the crossings are counted on the Syscall profile's path
 * (ntdll/unix/loader.c). A program that never presented a frame reports nothing. */

#include "include/ps4_framereport.h"

#ifdef WINEPS4_LITE  /* (Windows' background programs and launchers: no driver, no report) */
void ps4_frame_presented( void ) {}
int ps4_frame_report_on( void ) { return 0; }
#else

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/resource.h>
#include <sys/time.h>
#include <unistd.h>

#include "ps4_kit_diag.h"

#define REPORT_SECONDS 10
#define OWN_NAME       "frame report"
#define THREADS        256
#define SHOWN_THREADS  6
#define PLACES         25
#define SAMPLES        32768
#define MODULES        256
#define WAITS          5
#define KINDS          520   /* (ntdll's PS4_CROSSING_KINDS, 512, and the line for those not counted by kind) */
#define MINUTE         6     /* (blocks) */
#define MINUTE_PLACES  8192
#define MINUTE_LINES   4
#define LINE           470   /* (where a list goes on in a new line) */
#define LINE_MAX_BYTES 512   /* (a line with its end: a pipe takes no more in one piece, FreeBSD's PIPE_BUF) */

enum { IN_GAME, IN_DXVK, IN_WINE, IN_UNIX, IN_KERNEL, IN_OTHER, CLASSES };

struct thread_time
{
    int tid;
    char name[17];
    uint64_t run_start, run;             /* its CPU time as the window began, and now */
    uint64_t us, us_ready, us_lock;      /* the time looked at, ready with no core, on a kernel lock */
    struct { char key[9]; uint64_t us; } waits[WAITS];
    int looks;
};

struct module { unsigned long long base; unsigned int size, pdata[2]; int class; char name[28]; };

struct place { char name[48]; int class; unsigned int count; };

/* the main thread's samples since the last m lines */
static struct { struct place *places; unsigned int count, samples, megabytes[256]; } minute;

struct kind { unsigned long long key; const char *name; unsigned int count; unsigned long long ticks; };

int pthread_getthreadid_np( void );  /* (the PS4's) */

static char program[64];
static int main_tid;
static unsigned long long sample_us;

/* --- the frames (ps4_frame_presented) */
static volatile unsigned long long frames_presented;
static volatile unsigned long long frame_last_us, frame_longest_us;

/* --- the looks (look, on the starvation guard's thread); trylock: a look the report is in the way of is left out */
static pthread_mutex_t looks_lock = PTHREAD_MUTEX_INITIALIZER;
static struct thread_time threads[THREADS];
static int thread_count;
static struct { uint64_t at, frames; } looks_start, looks_end;
static unsigned int looks_in_window;
static int looks_known;  /* a window before this one: a thread that is new now began in this one */

static uint64_t now_us( void )
{
    struct timespec ts;
    clock_gettime( CLOCK_MONOTONIC, &ts );
    return (uint64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static inline uint64_t ticks_now( void )
{
    uint32_t lo, hi;
    __asm__ volatile( "rdtsc" : "=a" (lo), "=d" (hi) );
    return (uint64_t)hi << 32 | lo;
}

void ps4_frame_presented( void )
{
    if (!sample_us) return;
    {
        const uint64_t now = now_us(), last = __atomic_exchange_n( &frame_last_us, now, __ATOMIC_RELAXED );
        if (last && now - last > frame_longest_us) frame_longest_us = now - last;
        __atomic_fetch_add( &frames_presented, 1, __ATOMIC_RELAXED );
    }
}

static struct thread_time *find_thread( int tid )
{
    int i;

    for (i = 0; i < thread_count; i++) if (threads[i].tid == tid) return &threads[i];
    if (thread_count >= THREADS) return NULL;
    memset( &threads[thread_count], 0, sizeof(threads[0]) );
    threads[thread_count].tid = tid;
    return &threads[thread_count++];
}

/* a look at the threads: what each is at now it is taken to have been at since the last look */
static void look( const ps4_kstate_thread_t *seen, int count, unsigned long long at )
{
    uint64_t us;
    int i, j;

    if (pthread_mutex_trylock( &looks_lock )) return;
    us = looks_end.at && at > looks_end.at ? at - looks_end.at : 0;
    if (us > 2000000) us = 2000000;
    for (i = 0; i < count; i++)
    {
        const ps4_kstate_thread_t *s = &seen[i];
        struct thread_time *t = find_thread( s->tid );

        if (!t) continue;
        if (!t->run && !t->looks) t->run_start = looks_known ? 0 : s->runtime_us;
        if (s->runtime_us < t->run_start) t->run_start = 0;  /* (its id went to a new thread) */
        t->run = s->runtime_us;
        memcpy( t->name, s->name, sizeof(t->name) );
        t->looks++;
        t->us += us;
        if (s->on_lock) t->us_lock += us;
        else if (s->stat == 2 && s->oncpu == 0xff) t->us_ready += us;
        else if (s->stat == 3)
        {
            for (j = 0; j < WAITS - 1 && t->waits[j].us && strcmp( t->waits[j].key, s->wmesg ); j++) ;
            if (!t->waits[j].us) memcpy( t->waits[j].key, s->wmesg, sizeof(t->waits[j].key) );
            else if (strcmp( t->waits[j].key, s->wmesg )) strcpy( t->waits[j].key, "others" );
            t->waits[j].us += us;
        }
    }
    looks_end.at = at;
    looks_end.frames = frames_presented;
    if (!looks_start.at) looks_start = looks_end;
    looks_in_window++;
    pthread_mutex_unlock( &looks_lock );
}

/* (with looks_lock) the next window: the threads gone are dropped */
static void looks_turn( void )
{
    int i, k;

    if (!looks_in_window) return;  /* (not one look: nothing is known, the next window has this one's time too) */
    for (i = k = 0; i < thread_count; i++)
    {
        if (!threads[i].looks) continue;
        threads[k] = threads[i];
        threads[k].run_start = threads[k].run;
        threads[k].us = threads[k].us_ready = threads[k].us_lock = 0;
        threads[k].looks = 0;
        memset( threads[k].waits, 0, sizeof(threads[k].waits) );
        k++;
    }
    thread_count = k;
    looks_start = looks_end;
    looks_in_window = 0;
    looks_known = 1;
}

/* --- a line of the report, written in one piece: every program writes into the log's one pipe, and stdio, which has no
 * buffer there, writes a line's text and its end one after the other (lines of others got between them) */
struct line { char text[LINE_MAX_BYTES]; int len; };

__attribute__((format(printf, 2, 3))) static void put( struct line *l, const char *format, ... )
{
    va_list args;
    int n;

    va_start( args, format );
    n = vsnprintf( l->text + l->len, sizeof(l->text) - l->len, format, args );
    va_end( args );
    if (n > 0) l->len += n;
    if (l->len >= (int)sizeof(l->text)) l->len = sizeof(l->text) - 1;
}

static unsigned int report_bytes;  /* this block's */

static void write_line( struct line *l )
{
    if (!l->len) return;
    l->text[l->len++] = '\n';  /* (over the 0) */
    report_bytes += l->len;
    if (write( 2, l->text, l->len ) < 0) report_bytes -= l->len;  /* (a full pipe: the line is lost, nobody waits) */
    l->len = 0;
}

/* --- where code is */
static struct module *modules;
static int module_count;

/* (up to the next blank or dash) names in a report have no spaces or commas: a script reads them */
static void copy_name( char *out, size_t size, const char *in, int no_ending )
{
    const char *dot = no_ending ? strrchr( in, '.' ) : NULL;
    size_t n = 0;

    for (; *in && in != dot && n + 1 < size; in++)
        out[n++] = *in <= ' ' || *in == ',' || *in == '+' || *in == '~' || *in >= 0x7f ? '_' : *in;
    out[n] = 0;
}

static int same_name( const char *a, const char *b )
{
    for (; *a && *b; a++, b++)
        if ((*a >= 'A' && *a <= 'Z' ? *a + 32 : *a) != (*b >= 'A' && *b <= 'Z' ? *b + 32 : *b)) return 0;
    return *a == *b;
}

static int module_class( const char *name, int builtin )
{
    static const char *const dxvk[] = { "d3d8", "d3d9", "d3d10", "d3d10_1", "d3d10core", "d3d11", "dxgi", "d3d12", "d3d12core" };
    unsigned int i;

    if (builtin) return IN_WINE;
    for (i = 0; i < sizeof(dxvk) / sizeof(dxvk[0]); i++) if (same_name( name, dxvk[i] )) return IN_DXVK;
    return IN_GAME;
}

static int by_base( const void *a, const void *b )
{
    const struct module *x = a, *y = b;
    return x->base < y->base ? -1 : x->base > y->base;
}

static void read_modules( void )
{
    char name[128];
    int builtin, i;

    for (i = module_count = 0; module_count < MODULES; i++)
    {
        struct module *m = &modules[module_count];
        if (!ps4_report_module( i, &m->base, &m->size, m->pdata, &builtin, name, sizeof(name) )) break;
        if (same_name( name, program )) strcpy( m->name, "exe" ), m->class = IN_GAME;
        else
        {
            copy_name( m->name, sizeof(m->name), name, 1 );
            m->class = module_class( m->name, builtin );
        }
        module_count++;
    }
    qsort( modules, module_count, sizeof(modules[0]), by_base );
}

static const struct module *find_module( unsigned long long address )
{
    int lo = 0, hi = module_count;

    while (lo < hi)
    {
        const int mid = (lo + hi) / 2;
        if (address < modules[mid].base) hi = mid;
        else if (address - modules[mid].base >= modules[mid].size) lo = mid + 1;
        else return &modules[mid];
    }
    return NULL;
}

/* the function of this program's own code (Wine's Unix side, the driver) or of a library of the system's that an
 * address is in: its name in the report and its bounds; 0: neither */
static int unix_place( unsigned long long address, struct place *p, unsigned long long range[2] );

#if !defined(PS4_FRAME_REPORT_PC) || defined(PS4_FRAME_REPORT_TEST)
/* the function of an unwind table (.eh_frame_hdr's: from its head, (function, its record) in order as 32-bit offsets from
 * the head; the record has the function's length behind its start) that an address is in: 1 and its bounds. 0: in none,
 * most of the C library's code (printf, sin) has no records: the 16 bytes around it, not the function before */
static int unwind_function( const unsigned char *hdr, size_t size, unsigned long long address, unsigned long long range[2] )
{
    const unsigned long long top = (unsigned long long)hdr;
    const int64_t at = (int64_t)(address - top);
    unsigned int count = 0, lo = 0, hi, bytes;
    const int32_t *table = (const int32_t *)(hdr + 12);

    range[0] = address & ~15ull;
    range[1] = range[0] + 16;
    if (size > 12 && hdr[0] == 1 && hdr[2] == 0x03 && hdr[3] == 0x3b) memcpy( &count, hdr + 8, 4 );
    if (count > (size - 12) / 8) count = 0;
    if (!count || table[0] > at) return 0;
    for (hi = count; hi - lo > 1; )
    {
        const unsigned int mid = lo + (hi - lo) / 2;
        if (table[2 * mid] <= at) lo = mid;
        else hi = mid;
    }
    /* (its length, its common record, its start, how long: each 4 bytes, with the encoding this table has too) */
    memcpy( &bytes, hdr + table[2 * lo + 1] + 12, 4 );
    if (at - table[2 * lo] >= bytes) return 0;
    range[0] = top + table[2 * lo];
    range[1] = range[0] + bytes;
    return 1;
}
#endif

#ifdef PS4_FRAME_REPORT_PC  /* (tests: a PC's shared libraries) */
# ifndef PS4_FRAME_REPORT_TEST
#  include <dlfcn.h>
#  include <unwind.h>
static int unix_place( unsigned long long address, struct place *p, unsigned long long range[2] )
{
    Dl_info info;
    char name[32];
    void *start;

    if (!dladdr( (void *)address, &info ) || !info.dli_fbase) return 0;
    copy_name( name, sizeof(name), strrchr( info.dli_fname, '/' ) ? strrchr( info.dli_fname, '/' ) + 1 : info.dli_fname, 0 );
    start = _Unwind_FindEnclosingFunction( (void *)address );
    range[0] = start ? (unsigned long long)start : address & ~0xffull;
    range[1] = start ? address + 1 : (address & ~0xffull) + 0x100;
    p->class = strncmp( name, "libc.", 5 ) ? IN_UNIX : IN_OTHER;
    snprintf( p->name, sizeof(p->name), "%s%s%llx", name, start ? "+" : "~", range[0] - (unsigned long long)info.dli_fbase );
    return 1;
}
# endif
#else
extern const unsigned char __text_start[], __eh_frame_hdr_start[], __eh_frame_hdr_end[];  /* (ps4-kit's linker script) */
int sceKernelGetModuleInfoForUnwind( const void *address, int flags, void *info );

static int unix_place( unsigned long long address, struct place *p, unsigned long long range[2] )
{
    const unsigned char *hdr = __eh_frame_hdr_start;
    const unsigned long long base = (unsigned long long)__text_start, top = (unsigned long long)hdr;
    struct { uint64_t size; char name[256]; uint64_t eh_hdr, eh, eh_size, base, bytes; char more[512]; } info;

    if (address >= base && address < top)
    {
        const int found = unwind_function( hdr, __eh_frame_hdr_end - hdr, address, range );

        p->class = IN_UNIX;
        snprintf( p->name, sizeof(p->name), "unix%s%llx", found ? "+" : "~", range[0] - base );
        return 1;
    }
    memset( &info, 0, sizeof(info) );
    info.size = 0x130;
    if (!sceKernelGetModuleInfoForUnwind( (const void *)address, 1, &info ) && info.name[0] && info.base && info.base <= address)
    {
        char name[24];

        info.name[sizeof(info.name) - 1] = 0;
        copy_name( name, sizeof(name), info.name, 1 );
        range[0] = address & ~0xffull;
        range[1] = range[0] + 0x100;
        p->class = IN_OTHER;
        snprintf( p->name, sizeof(p->name), "%s~%llx", name, range[0] > info.base ? range[0] - info.base : 0 );
        return 1;
    }
    return 0;
}
#endif

static void sample_place( const struct ps4_code_sample *s, struct place *p, unsigned long long range[2] )
{
    const struct module *m;

    range[0] = s->rip & ~0x3fffull;
    range[1] = range[0] + 0x4000;
    if ((m = find_module( s->rip )))
    {
        const unsigned int rva = (unsigned int)(s->rip - m->base);
        unsigned int in[2];
        int found = m->pdata[1] ? ps4_report_function( m->base, m->pdata, rva, in ) : -1;

        if (found < 0) in[0] = rva & ~0xffu, in[1] = in[0] + 0x100;
        range[0] = m->base + in[0];
        range[1] = m->base + in[1];
        p->class = m->class;
        snprintf( p->name, sizeof(p->name), "%s%s%x", m->name, found > 0 ? "+" : "~", in[0] );
    }
    else if (!unix_place( s->rip, p, range ))
    {
        p->class = IN_OTHER;
        snprintf( p->name, sizeof(p->name), "at~%llx", range[0] );
    }
    if (s->call)  /* (the kernel's work: by its number, or else by who asked) */
    {
        char from[sizeof(p->name)];

        range[0] = s->rip, range[1] = s->rip + 1;
        p->class = IN_KERNEL;
        memcpy( from, p->name, sizeof(from) );
        if (s->call != 0xffff) snprintf( p->name, sizeof(p->name), "sys%u", s->call );
        else snprintf( p->name, sizeof(p->name), "sys:%.40s", from );
    }
}

static int by_place( const void *a, const void *b )
{
    const struct ps4_code_sample *x = a, *y = b;
    if (x->tid != y->tid) return x->tid < y->tid ? -1 : 1;
    if (!x->call != !y->call) return x->call ? 1 : -1;
    return x->rip < y->rip ? -1 : x->rip > y->rip;
}

static int by_count( const void *a, const void *b )
{
    const struct place *x = a, *y = b;
    return x->count > y->count ? -1 : x->count < y->count;
}

static int by_name( const void *a, const void *b )
{
    return strcmp( ((const struct place *)a)->name, ((const struct place *)b)->name );
}

/* a block's places of the main thread, and its samples in the program's own code by megabyte */
static void minute_add( const struct place *places, unsigned int n, const struct ps4_code_sample *s, unsigned int count )
{
    const struct module *exe = NULL;
    unsigned int i;

    if (!minute.places) return;
    if (n > MINUTE_PLACES - minute.count) n = MINUTE_PLACES - minute.count;
    memcpy( minute.places + minute.count, places, n * sizeof(places[0]) );
    minute.count += n;
    minute.samples += count;
    for (i = 0; i < (unsigned int)module_count; i++) if (!strcmp( modules[i].name, "exe" )) exe = &modules[i];
    for (i = 0; exe && i < count; i++)
        if (!s[i].call && s[i].rip >= exe->base && s[i].rip - exe->base < exe->size)
            minute.megabytes[(s[i].rip - exe->base) >> 20 & 255]++;
}

static void minute_report( const char *tag )
{
    const double percent = minute.samples ? 100.0 / minute.samples : 0;
    unsigned int i, n = 0, lines = 0, most;
    struct line l = { "", 0 };

    for (;;)
    {
        for (i = most = 0; i < 256; i++) if (minute.megabytes[i] > minute.megabytes[most]) most = i;
        if (!minute.megabytes[most] || l.len > LINE - 20) break;
        if (!l.len) put( &l, "%s r %d: ", tag, main_tid );
        else put( &l, ", " );
        put( &l, "%x %.1f", most, minute.megabytes[most] * percent );
        minute.megabytes[most] = 0;
    }
    write_line( &l );
    if (minute.count)
    {
        qsort( minute.places, minute.count, sizeof(minute.places[0]), by_name );
        for (i = 1; i < minute.count; i++)
            if (!strcmp( minute.places[n].name, minute.places[i].name )) minute.places[n].count += minute.places[i].count;
            else minute.places[++n] = minute.places[i];
        qsort( minute.places, ++n, sizeof(minute.places[0]), by_count );
    }
    for (i = 0; i < n; i++)
    {
        if (l.len > LINE - 40)
        {
            write_line( &l );
            if (++lines == MINUTE_LINES) break;
        }
        if (!l.len) put( &l, "%s m %d: ", tag, main_tid );
        else put( &l, ", " );
        put( &l, "%s %.2f", minute.places[i].name, minute.places[i].count * percent );
    }
    write_line( &l );
    minute.count = minute.samples = 0;
    memset( minute.megabytes, 0, sizeof(minute.megabytes) );
}

/* a thread's samples (sorted by_place, all of one thread): its shares, its places */
static void report_code( const char *tag, int tid, const struct ps4_code_sample *s, unsigned int count )
{
    static const char *const names[CLASSES] = { "game", "dxvk", "wine", "unix", "kernel", "other" };
    static struct place places[2048];
    unsigned int in[CLASSES] = { 0 }, n = 0, i, k;
    unsigned long long range[2] = { 0, 0 };
    struct place p = { .name = "" };
    struct line l = { "", 0 };

    for (i = 0; i < count; i++)
    {
        if (!i || s[i].rip < range[0] || s[i].rip >= range[1] || !s[i].call != !s[i - 1].call) sample_place( &s[i], &p, range );
        in[p.class]++;
        for (k = n; k && strcmp( places[k - 1].name, p.name ); k--) ;  /* (sorted by address: mostly the last one) */
        if (k) places[k - 1].count++;
        else if (n < sizeof(places) / sizeof(places[0])) places[n] = p, places[n++].count = 1;
    }
    put( &l, "%s s %d: %u samples:", tag, tid, count );
    for (i = 0; i < CLASSES; i++) put( &l, " %s %.1f", names[i], count ? in[i] * 100.0 / count : 0.0 );
    write_line( &l );
    qsort( places, n, sizeof(places[0]), by_count );
    for (i = 0; i < n && i < PLACES; i++)
    {
        if (l.len > LINE - 60) write_line( &l );
        if (!l.len) put( &l, "%s c %d: ", tag, tid );
        else put( &l, ", " );
        put( &l, "%s %.1f", places[i].name, places[i].count * 100.0 / count );
    }
    write_line( &l );
    if (tid == main_tid) minute_add( places, n, s, count );
}

/* --- the crossings */
struct kinds { struct kind of[KINDS]; int count; unsigned long long ticks; };

static void add_kind( void *arg, unsigned long long key, const char *name, unsigned int count, unsigned long long ticks )
{
    struct kinds *k = arg;

    k->ticks += ticks;
    if (k->count < KINDS) k->of[k->count++] = (struct kind){ key, name, count, ticks };
}

static int by_ticks( const void *a, const void *b )
{
    const struct kind *x = a, *y = b;
    if (x->ticks != y->ticks) return x->ticks > y->ticks ? -1 : 1;
    return x->count > y->count ? -1 : x->count < y->count;
}

static void report_crossings( const char *tag, int tid, struct kinds *k, unsigned int total, double frames, double ticks_ms )
{
    struct line l = { "", 0 };
    int i;

    qsort( k->of, k->count, sizeof(k->of[0]), by_ticks );
    put( &l, "%s x %d: %.1f crossings %.2f ms", tag, tid, total / frames, k->ticks / ticks_ms / frames );
    for (i = 0; i < k->count && i < 14 && l.len < LINE - 60; i++)
    {
        const struct kind *of = &k->of[i];
        struct place p = { .name = "" };
        unsigned long long range[2];

        put( &l, i ? ", " : ": " );
        if (of->name) put( &l, "%.40s", of->name );
        else if (of->key < 0x10000) put( &l, "call%llx", of->key );
        else if (unix_place( of->key, &p, range )) put( &l, "%s", p.name );
        else put( &l, "at~%llx", of->key );
        put( &l, " %.1f %.2f", of->count / frames, of->ticks / ticks_ms / frames );
    }
    write_line( &l );
}

/* --- the report */
#pragma weak ac_ps4_get_gpu_busy
extern void ac_ps4_get_gpu_busy( uint64_t *busy_ticks, uint64_t *span_ticks );  /* (ps4-kit's driver: 100 MHz) */

struct figures { uint64_t us, ticks, frames, gpu; struct rusage usage; };

static void read_figures( struct figures *f )
{
    uint64_t span = 0;

    memset( f, 0, sizeof(*f) );
    f->us = now_us();
    f->ticks = ticks_now();
    f->frames = frames_presented;
    if (ac_ps4_get_gpu_busy) ac_ps4_get_gpu_busy( &f->gpu, &span );
    getrusage( RUSAGE_SELF, &f->usage );
}

static int by_cpu( const void *a, const void *b )
{
    const struct thread_time *x = a, *y = b;
    const uint64_t cx = x->run - x->run_start, cy = y->run - y->run_start;
    return cx > cy ? -1 : cx < cy;
}

static void report_thread_times( const char *tag, const struct thread_time *t, double window_us, double frames )
{
    const double cpu = (t->run - t->run_start) / 1e3, window = window_us / 1e3;
    const double part = t->us ? window / t->us : 0;  /* (a look's time to the window's) */
    double ready = (t->us_ready + t->us_lock) * part, rest = window - cpu - ready, asleep = 0;
    struct line l = { "", 0 };
    char name[20];
    int i;

    /* the CPU time is exact, the looks are not: what is left of the frame is the wait, shared out by the looks */
    if (rest < 0) ready = ready + rest > 0 ? ready + rest : 0, rest = 0;
    for (i = 0; i < WAITS; i++) asleep += t->waits[i].us;
    copy_name( name, sizeof(name), t->name[0] ? t->name : "-", 0 );
    put( &l, "%s t %d %s%s: cpu %.2f ready %.2f wait %.2f", tag, t->tid, name, t->tid == main_tid ? ", main" : "",
         cpu / frames, ready / frames, rest / frames );
    for (i = 0; i < WAITS && t->waits[i].us; i++)
    {
        char key[12];

        copy_name( key, sizeof(key), t->waits[i].key[0] ? t->waits[i].key : "-", 0 );
        put( &l, "%s%s %.2f", i ? ", " : " (", key, rest * t->waits[i].us / asleep / frames );
    }
    if (i) put( &l, ")" );
    write_line( &l );
}

static void report( unsigned int number, const struct figures *was, const struct figures *now, uint64_t *cursor,
                    struct ps4_code_sample *samples )
{
    static struct thread_time order[THREADS];
    static struct kinds kinds[2];
    static int live[THREADS];
    const double us = (double)(now->us - was->us), frames_shown = (double)(now->frames - was->frames);
    const double frames = frames_shown >= 1 ? frames_shown : 1;  /* (none in the whole window, a load: as if one) */
    const double ticks_ms = (now->ticks - was->ticks) / us * 1e3;
    double window, window_frames, cpu_all = 0, own = 0;
    unsigned int total[2] = { 0, 0 }, crossings = 0, count, at, looks, start;
    int n, i, k, chosen[2] = { -1, -1 };
    unsigned long long longest;
    struct line l = { "", 0 };
    char tag[40];

    /* the samples, sorted by thread and place; more than fit (Code profile's rate): the first ones */
    count = ps4_code_samples_next( cursor, samples, SAMPLES );
    if (count == SAMPLES) while (ps4_code_samples_next( cursor, samples + SAMPLES - 256, 256 ) == 256) ;
    qsort( samples, count, sizeof(samples[0]), by_place );

    pthread_mutex_lock( &looks_lock );
    n = thread_count;
    memcpy( order, threads, n * sizeof(order[0]) );
    window = (double)(looks_end.at - looks_start.at);
    window_frames = (double)(looks_end.frames - looks_start.frames);
    looks = looks_in_window;
    looks_turn();
    pthread_mutex_unlock( &looks_lock );
    if (window_frames < 1) window_frames = 1;

    qsort( order, n, sizeof(order[0]), by_cpu );
    if (n) chosen[0] = 0;
    if (n > 1) chosen[1] = 1;
    for (i = 2; i < n; i++) if (order[i].tid == main_tid) chosen[1] = i;
    /* every thread's crossings are taken (the next window begins for all of them), two threads' kept */
    for (i = 0; i < n; i++)
    {
        unsigned int c;

        cpu_all += order[i].run - order[i].run_start;
        if (!strcmp( order[i].name, OWN_NAME )) own = order[i].run - order[i].run_start;
        live[i] = order[i].tid;
        for (k = 0; k < 2 && chosen[k] != i; k++) ;
        if (k < 2) kinds[k].count = 0, kinds[k].ticks = 0;
        c = ps4_report_crossings( order[i].tid, k < 2 ? add_kind : NULL, k < 2 ? &kinds[k] : NULL );
        if (k < 2) total[k] = c;
        crossings += c;
    }
    if (looks && n < THREADS) ps4_report_crossings_live( live, n );  /* (all of them are known) */
    longest = __atomic_exchange_n( &frame_longest_us, 0, __ATOMIC_RELAXED );

    report_bytes = 0;
    snprintf( tag, sizeof(tag), "wineps4: fr%d.%u", (int)getpid(), number );
    put( &l, "wineps4: frame report %u of %s (pid %d): %.1f s, %.0f frames, %.1f a second, %.2f ms a frame, the longest %.0f ms",
         number, program, (int)getpid(), us / 1e6, frames_shown, frames_shown * 1e6 / us, us / 1e3 / frames, longest / 1e3 );
    if (now->gpu > was->gpu) put( &l, "; GPU %.2f ms a frame", (now->gpu - was->gpu) / 1e5 / frames );
    put( &l, "; %.1f page faults a frame, %.1f from the disk; %.1f switches, %.1f forced; every thread: %.2f ms of CPU, "
         "%.1f crossings; the report: %.2f%% of a core, %.0f samples a second, %u looks",
         (now->usage.ru_minflt - was->usage.ru_minflt) / frames, (now->usage.ru_majflt - was->usage.ru_majflt) / frames,
         (now->usage.ru_nvcsw + now->usage.ru_nivcsw - was->usage.ru_nvcsw - was->usage.ru_nivcsw) / frames,
         (now->usage.ru_nivcsw - was->usage.ru_nivcsw) / frames, cpu_all / 1e3 / window_frames, crossings / frames,
         window ? own * 100 / window : 0, count * 1e6 / us, looks );
    write_line( &l );

    for (i = 0; i < n && i < SHOWN_THREADS; i++) report_thread_times( tag, &order[i], window, window_frames );
    if (chosen[1] >= SHOWN_THREADS) report_thread_times( tag, &order[chosen[1]], window, window_frames );
    read_modules();
    for (k = 0; k < 2; k++)
    {
        if (chosen[k] < 0) continue;
        i = order[chosen[k]].tid;
        report_crossings( tag, i, &kinds[k], total[k], frames, ticks_ms );
        for (start = 0; start < count && samples[start].tid != (uint32_t)i; start++) ;
        for (at = start; at < count && samples[at].tid == (uint32_t)i; at++) ;
        if (at > start) report_code( tag, i, samples + start, at - start );
    }
    if (number % MINUTE == 0) minute_report( tag );
}

/* a window without a report (no frame was shown yet): what was gathered in it isn't the first report's */
static void skip_window( uint64_t *cursor, struct ps4_code_sample *samples )
{
    static int live[THREADS];
    int i, n, looks;

    while (ps4_code_samples_next( cursor, samples, SAMPLES ) == SAMPLES) ;
    pthread_mutex_lock( &looks_lock );
    n = thread_count;
    for (i = 0; i < n; i++) live[i] = threads[i].tid;
    looks = looks_in_window;
    looks_turn();
    pthread_mutex_unlock( &looks_lock );
    for (i = 0; i < n; i++) ps4_report_crossings( live[i], NULL, NULL );
    if (looks && n < THREADS) ps4_report_crossings_live( live, n );
}

static void *report_thread( void *arg )
{
    const struct timespec quarter = { 0, 250000000 };
    struct ps4_code_sample *samples = calloc( SAMPLES, sizeof(*samples) );
    struct figures was, now;
    unsigned int number = 0;
    uint64_t cursor = 0;
    int guard = !arg;
    sigset_t all;

    sigfillset( &all );
    pthread_sigmask( SIG_BLOCK, &all, NULL );  /* (Wine's signals are its own threads', the timer's the others') */
    ps4_kit_name_thread( OWN_NAME );
    modules = calloc( MODULES, sizeof(*modules) );
    minute.places = calloc( MINUTE_PLACES, sizeof(*minute.places) );  /* (none: no m lines) */
    if (!samples || !modules || (!guard && ps4_kstate_init( OWN_NAME )))
    {
        fprintf( stderr, "wineps4: frame report of %s: %s\n", program,
                 samples && modules ? ps4_kstate_calibration() : "no memory for it" );
        return NULL;
    }
    read_figures( &was );
    for (;;)
    {
        nanosleep( &quarter, NULL );
        if (!guard)  /* (no starvation guard whose looks could be shared: its own) */
        {
            static ps4_kstate_thread_t seen[THREADS];
            const uint64_t at = now_us();
            const int n = ps4_kstate_read( seen, THREADS );
            if (n > 0) look( seen, n, at );
        }
        if (now_us() - was.us < REPORT_SECONDS * 1000000ull) continue;
        read_figures( &now );
        if (now.frames) report( ++number, &was, &now, &cursor, samples );
        else skip_window( &cursor, samples );
        was = now;
    }
    return NULL;
}

/* ntdll's Unix side counts crossings and keeps the modules' list only for a program that has the report */
int ps4_frame_report_on( void )
{
#ifdef PS4_FRAME_REPORT_PC  /* (tests: it starts there with the first frame) */
    const char *setting = getenv( "WINEPS4_FRAME_REPORT" );
    return setting && !strcmp( setting, "1" );
#else
    return sample_us != 0;
#endif
}

void ps4_frame_report_start( const char *image )
{
    const char *setting = getenv( "WINEPS4_FRAME_REPORT" ), *name = image, *p;
    unsigned long long tick = 1000;
    pthread_attr_t attr;
    pthread_t thread;
    int err, guard, i;

    if (!setting || strcmp( setting, "1" )) return;
    for (p = image; *p; p++) if (*p == '\\' || *p == '/') name = p + 1;
    snprintf( program, sizeof(program), "%s", name );
#ifndef PS4_FRAME_REPORT_PC
    {
        struct { int hz, tick, spare, stathz, profhz; } rate = { 0 };
        int mib[2] = { 1 /* CTL_KERN */, 12 /* KERN_CLOCKRATE */ };
        size_t len = sizeof(rate);
        int sysctl( const int *mib, unsigned int count, void *old, size_t *old_len, const void *new_value, size_t new_len );

        if (!sysctl( mib, 2, &rate, &len, NULL, 0 ) && rate.tick >= 100 && rate.tick <= 20000) tick = rate.tick;
        main_tid = pthread_getthreadid_np();
    }
#else
    main_tid = getpid();
#endif
    /* 11 of the kernel's clock ticks: the timer counts the CPU time of every core's thread at each, so with as many
     * busy cores as it has ticks (or a multiple) it would always end on the same core's thread. So a number of ticks
     * that has no common factor with 1 to 7 cores, near 10 ms; or 1, all cores' threads each time */
    {
        static const unsigned int primes[] = { 11, 13, 17, 23, 31, 41, 53, 71, 101 };

        for (i = 0; i < (int)(sizeof(primes) / sizeof(primes[0])) - 1 && primes[i] * tick < 10000; i++) ;
        sample_us = tick >= 5000 ? tick : primes[i] * tick;
    }
    err = ps4_code_samples_start( (unsigned int)sample_us );
    guard = !ps4_guard_set_look( look );
    pthread_attr_init( &attr );
    pthread_attr_setstacksize( &attr, 128 << 10 );
    if ((i = pthread_create( &thread, &attr, report_thread, guard ? NULL : program )))
    {
        sample_us = 0;  /* (ps4_frame_report_on) */
        ps4_guard_set_look( NULL );
        fprintf( stderr, "wineps4: frame report of %s: no thread for it (%d)\n", program, i );
        pthread_attr_destroy( &attr );
        return;
    }
    pthread_detach( thread );
    pthread_attr_destroy( &attr );
    fprintf( stderr, "wineps4: frame report of %s: every %d s; a sample every %llu us of its CPU time (the kernel's tick: %llu us), "
             "%s (%d); looks: %s\n", program, REPORT_SECONDS, sample_us, tick, err ? "refused" : "on", err,
             guard ? "the starvation guard's" : "its own" );
}

#endif /* !WINEPS4_LITE */
