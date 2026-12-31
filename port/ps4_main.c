/* WinePS4: the app's entry point - the desktop (shell/) on the main thread, and Wine's loader
 * (loader/main.c) on a thread of its own for the program picked there.
 *
 *  /data/WinePS4/wine.log   everything Wine writes to stdout/stderr, and the program's console output
 *                           (also shown in the desktop's Terminal), each line with the seconds since
 *                           the app started
 *  /data/WinePS4/env.txt    optional KEY=VALUE lines put in the environment first (WINEDEBUG=+server);
 *                           the desktop's Settings write its switches there
 *  /data/WinePS4/launch.txt the program to run now (one argument per line): the desktop writes it,
 *                           then restarts the app; removed once read
 *  /data/WinePS4/run.txt    optional, for testing: a program to run at every start, like launch.txt
 *  /data/WinePS4/prefix     the Wine prefix, copied from the package (/app0/wine/prefix) on first run
 *  /data/WinePS4/crash.log  ps4-kit's report of a crash (boot-trace.log: the start up to it)
 *  /data/WinePS4/hang.log   where Wine's threads are when the program has not finished after
 *                           WINEPS4_HANG_DUMP seconds (Settings > Diagnostics > Hang report; off
 *                           without it: services, explorer.exe and windowed programs run on)
 *
 * The programs are processes of their own: the desktop has the PS4 start each one as a local process
 * of the app (the ones programs start too: port/ps4_spawn_desk.c), which the system suspends and ends
 * with the app; Power > Exit ends them first (ps4_end_programs). Windows' background programs, and
 * any program once the PS4's 7 run, the desktop starts itself, outside the app's own processes: with
 * regular flexible memory only, ending with the desktop. Where the PS4 refuses local processes, they
 * are the desktop's forked children, which end themselves when the desktop is gone (the lifeline). */
#include <ctype.h>
#include <dirent.h>
#include <pthread.h>
#include <signal.h>
#include <machine/sysarch.h>
#include <sys/ucontext.h>
#include <stdarg.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "ps4_kit_diag.h"
#include "ps4_kit.h"
#include "../shell/shell.h"
#include "include/ps4_display.h"
#include "include/ps4_engine.h"
#include "include/ps4_line.h"
#include "include/ps4_prio.h"

int32_t sceKernelIsNeoMode( void );   /* libkernel: a PS4 Pro that runs the app in its own mode */
int32_t sceKernelHasNeoMode( void );  /* a PS4 Pro */

#define DESKTOP_LOCK_FILE "/data/WinePS4/.desktop-lock"  /* locked by the desktop while it runs */
#define DESKTOP_PID_FILE  "/data/WinePS4/.desktop-pid"   /* the desktop's pid, written as it starts */

/* a system call before anything is set up: no errno, no libc (-errno when it failed) */
static long early_syscall3( long number, long a, long b, long c )
{
    long ret;
    unsigned char failed;

    __asm__ volatile( "syscall\n\tsetc %1"
                      : "=a" (ret), "=qm" (failed)
                      : "a" (number), "D" (a), "S" (b), "d" (c)
                      : "rcx", "r8", "r9", "r10", "r11", "memory", "cc" );
    return failed ? -ret : ret;
}

static long desktop_lock = -1;  /* the desktop's descriptor of DESKTOP_LOCK_FILE, locked */

/* A program process: the desktop holds the lock. Otherwise this is the desktop, which takes it now
 * (FreeBSD flags and numbers). (Its parent no longer tells: the PS4 starts the programs, as local
 * processes of the app.) */
static int is_program_process( void )
{
    long fd = early_syscall3( 5 /* SYS_open */, (long)DESKTOP_LOCK_FILE, 0x0202 /* O_RDWR | O_CREAT */, 0666 );
    long ret;

    if (fd < 0) return 0;  /* (no data folder yet: the very first start, the desktop's) */
    if ((ret = early_syscall3( 131 /* SYS_flock */, fd, 2 | 4 /* LOCK_EX | LOCK_NB */, 0 )) == 0)
    {
        early_syscall3( 92 /* SYS_fcntl */, fd, 2 /* F_SETFD */, 1 /* FD_CLOEXEC */ );
        desktop_lock = fd;
        return 0;
    }
    early_syscall3( 6 /* SYS_close */, fd, 0, 0 );
    return ret == -35 /* EWOULDBLOCK */;
}

int ps4_outside_process;  /* the desktop started this one itself, outside the PS4's 7 (port/ps4_wine_vm.c) */

/* A program process the desktop started itself (past the PS4's 7, or forked where the PS4 starts
 * none: port/ps4_spawn_desk.c): its parent is the desktop. The PS4 starts the local processes (their
 * parent is the system's). */
static int started_by_desktop( void )
{
    char text[16];
    long fd = early_syscall3( 5 /* SYS_open */, (long)DESKTOP_PID_FILE, 0 /* O_RDONLY */, 0 ), n, pid = 0, i;

    if (fd < 0) return 0;
    n = early_syscall3( 3 /* SYS_read */, fd, (long)text, sizeof(text) - 1 );
    early_syscall3( 6 /* SYS_close */, fd, 0, 0 );
    for (i = 0; i < n && text[i] >= '0' && text[i] <= '9'; i++) pid = pid * 10 + text[i] - '0';
    return pid > 0 && early_syscall3( 39 /* SYS_getppid */, 0, 0, 0 ) == pid;
}

static void write_desktop_pid( void )
{
    FILE *f = fopen( DESKTOP_PID_FILE, "w" );

    if (!f) return;
    fprintf( f, "%d\n", (int)getpid() );
    fclose( f );
}

/* The C heap of a program process comes from direct memory. The system's flexible memory is one
 * pool shared by every process of the app, and the PS4 itself takes from it: the desktop's 256 MiB
 * and 128 MiB for each program used it all up (v00.40: winedevice.exe, the 4th, got nothing and
 * hung, and the PS4 froze; v00.32's explorer.exe the same). The desktop keeps its heap there.
 * Called while the system libraries start, before _start, main and any allocation: no environment
 * yet, so the desktop's lock is what tells. (v00.33-v00.41 never ran this: ps4_kit.h declared it
 * weak, and the linker kept the kit's empty one.) The log tag shows in boot-trace.log which one ran. */
void ps4_kit_configure_heap( ps4_kit_heap_options *options )
{
    if (!is_program_process())
    {
        /* the desktop's heap in direct memory too (the app's, which it is): the system's flexible
         * memory is what the PS4 itself and the processes outside the 7 live on (v00.52: with this
         * heap's 256 MiB there and four of them outside, a new local process could not get its C
         * library's memory, "Failed to create the system memory", and the PS4 closed the app) */
        options->log_tag = "desktop";
        options->source_order = PS4_KIT_HEAP_DIRECT_FIRST;
        /* (v01.65: 384 MiB until then, all of it taken from the games at once, and 134 were the most ever used; more comes
         * 64 MiB at a time) */
        options->direct_max = 192u << 20;
        options->overflow_direct_max = 64u << 20;
        options->max_overflow_heaps = 8;
        options->overflow_direct_reserve = 256u << 20;
        options->overflow_direct_last = 16u << 20;  /* (as the programs': a malloc that fails here ends the desktop and every program) */
        options->system_pool_max = 128u << 20;  /* (only if direct memory failed) */
        return;
    }
    if (started_by_desktop())
    {
        /* outside the system's processes of the app: none of the app's direct memory (what the
         * PS4's suspend and close of the app tear down, v00.42) and none of its system pool;
         * regular flexible memory, from one pool all of them share with the PS4 (v00.51: 96 MiB
         * heaps took it all by the third): 16 MiB, and 16 MiB more at a time as the heap fills,
         * 3 times at most */
        ps4_outside_process = 1;
        options->log_tag = "outside";
        options->regular_only = 1;
        options->regular_max = 16u << 20;
        options->max_overflow_heaps = 3;
        return;
    }
    options->log_tag = "program";
    options->source_order = PS4_KIT_HEAP_DIRECT_FIRST;
    /* 64 MiB, and 64 MiB more at a time as it fills (8 times at most): the C library's heap of a Wine
     * process holds Wine's own Unix-side data, a few dozen MiB (a game's shader compiles more), while
     * Windows' memory is the memory layer's; a direct mapping takes its whole size at once, used or
     * not, from the direct memory all the app's processes share (v00.58: 256 MiB each in six local
     * processes, and Steam's web helper ran out) */
    options->direct_max = 64u << 20;
    options->overflow_direct_max = 64u << 20;
    options->max_overflow_heaps = 16;  /* (8 before v01.57; small ones when memory is short) */
    options->overflow_direct_reserve = 256u << 20;  /* (what the memory layer keeps for the app too) */
    /* (v01.57) ... of all that is free, and down to 128 MiB before an allocation fails: a shader compiler got none
     * with 347 MiB free, because no one run held 16 + 256 MiB (issue #36) */
    /* (v01.65: 16 MiB, 128 before: Windows' memory and the GPU's now stop at 32 and 64, so this lasts longest. Wine and
     * the shader compilers have no way out of a malloc that fails; a game's VirtualAlloc or a texture has) */
    options->overflow_direct_last = 16u << 20;
    /* (the automatic arenas of threads that wait for the heap's lock come out of the main heap: a few small ones) */
    options->auto_arena_size = 2u << 20;
    options->max_auto_arenas = 6;
    /* never the system pool: what the PS4 itself and the processes outside the 7 live on, and when it
     * runs out the PS4 closes the whole app ("Failed to create the system memory": v00.53, and v00.59,
     * whose 64 MiB direct heaps the kit never tried, every program taking 128 MiB of the pool instead);
     * a program with no heap fails alone. Never regular flexible memory either (a forked child reads a
     * nonsense amount of it free, and tried 512 GiB, 256 GiB, ...). */
    options->system_pool_max = 0;
    options->regular_reserve = (size_t)-1 - (32u << 20);
}

#ifndef WINEPS4_VERSION
#define WINEPS4_VERSION "00.00"
#endif
const char ps4_version_text[] = WINEPS4_VERSION;  /* (port/ps4_wine_port.c: crash.log) */
static int start_failed;  /* the last start never drew (open_start_log) */

#define DATA_DIR   "/data/WinePS4"
#define PREFIX_DIR DATA_DIR "/prefix"

PS4_DIAG_DATA_DIR( DATA_DIR );

extern void __wine_main( int argc, char *argv[] );
extern void ps4_dirs_reset( void );
extern void ps4_thread_register( void );
extern void ps4_start_hang_watch( void );
extern void ps4_kit_set_min_thread_stack( size_t bytes );
extern void ps4_process_exit_now( int status ) __attribute__((noreturn));
/* the kernel's view of the app's threads, and the desktop's heartbeat for the programs (port/ps4_kstate.c) */
extern void ps4_heartbeat_open( void );
extern void ps4_heartbeat_beat( unsigned int beats );
extern void ps4_heartbeat_requests( unsigned int requests );
extern void ps4_heartbeat_child( int pid, const char *image );
extern void ps4_kstate_prepare( void );
extern void ps4_thread_profile_start( void );
extern void ps4_frame_report_start( const char *program );
extern void ps4_wine_kstate_report( const char *reason );
extern void (*ps4_kstate_log)( const char *line );
extern void ps4_thread_name( const char *name );
extern void ps4_memory_guard_start( void );
extern void ps4_touch_stack( size_t size );
extern void ps4_kstate_probe( void );
extern int ps4_child_name( int pid, char *name, size_t size );
extern int ps4_is_web_helper( const char *image );
extern void ps4_calls_report( struct ps4_line *l );

/* ntdll starts every thread on a 1 MiB stack of its own (kernel_stack_size, pthread_attr_setstack):
 * ps4-kit's 2 MiB minimum would grow it past its end */
#define WINE_KERNEL_STACK_SIZE 0x100000

static void logf_( const char *fmt, ... ) __attribute__((format(printf, 1, 2)));
static void logf_( const char *fmt, ... )
{
    va_list args;
    va_start( args, fmt );
    vfprintf( stderr, fmt, args );
    va_end( args );
}

static int log_fd = -1;
static struct timespec app_start;
/* the freeze report's (below): the log thread's and the desktop's loop's counts, what the log thread
 * is doing (0 reading the pipe, 1 writing wine.log, 2 giving the desktop its text) and its pipe */
static unsigned int output_beats, desktop_beats;
static volatile int output_state;
static int output_read_fd = -1;

/* wine.log onto the disk every 3 s while it grows (v00.78): v00.77's run ended in a kernel fault and a
 * restart by hand, and the file kept only its first 110 s (4.0 MB written, 2.4 MB on the disk). Its own
 * thread: a disk that stands holds it, never the log's writers. */
static unsigned int log_writes;

static void *log_sync_thread( void *arg )
{
    unsigned int synced = 0, now;

    ps4_thread_name( "log sync" );
    for (;;)
    {
        sleep( 3 );
        now = __atomic_load_n( &log_writes, __ATOMIC_RELAXED );
        if (now == synced || log_fd < 0) continue;
        synced = now;
        fsync( log_fd );
    }
    return NULL;
}

/* seconds since the app started */
static double app_seconds( void )
{
    struct timespec now;

    clock_gettime( CLOCK_MONOTONIC, &now );
    return (now.tv_sec - app_start.tv_sec) + (now.tv_nsec - app_start.tv_nsec) / 1e9;
}

/* stdout and stderr through a pipe: into wine.log, each line with the seconds since the app started
 * (what each start waits for), and the desktop's Terminal as they are */
static void *output_thread( void *arg )
{
    static char buffer[4096], out[4096 * 16];  /* (room for a time on every character) */
    ssize_t n;
    int fd = (int)(long)arg, line_start = 1;

    ps4_thread_register();  /* (its stack in the freeze report) */
    ps4_thread_name( "log" );
    while ((n = read( fd, buffer, sizeof(buffer) )) > 0)
    {
        output_state = 1;
        if (log_fd >= 0)
        {
            const char *p = buffer, *end = buffer + n;
            size_t len = 0;

            while (p < end)
            {
                const char *newline = memchr( p, '\n', end - p ), *next = newline ? newline + 1 : end;

                if (line_start) len += snprintf( out + len, sizeof(out) - len, "[%7.2f] ", app_seconds() );
                memcpy( out + len, p, next - p );
                len += next - p;
                line_start = newline != NULL;
                p = next;
            }
            write( log_fd, out, len );
            __atomic_add_fetch( &log_writes, 1, __ATOMIC_RELAXED );
        }
        output_state = 2;
        ps4_shell_output( buffer, n );
        output_state = 0;
        __atomic_add_fetch( &output_beats, 1, __ATOMIC_RELAXED );
    }
    return NULL;
}

/* a line straight into wine.log, not through the programs' pipe: the desktop's loop and the freeze
 * report, which must never wait for it */
void ps4_log_line( const char *text )
{
    char line[1024];
    int len;

    if (log_fd < 0) return;
    len = snprintf( line, sizeof(line) - 1, "[%7.2f] %s", app_seconds(), text );
    if (len > (int)sizeof(line) - 2) len = sizeof(line) - 2;
    if (len > 0 && line[len - 1] != '\n') line[len++] = '\n';
    write( log_fd, line, len );
    __atomic_add_fetch( &log_writes, 1, __ATOMIC_RELAXED );
}

/* the desktop's loop, each time round (the freeze report) */
void ps4_desktop_beat( void )
{
    ps4_heartbeat_beat( __atomic_add_fetch( &desktop_beats, 1, __ATOMIC_RELAXED ) );  /* (and the programs') */
}

static void open_log( void )
{
    int fds[2];
    pthread_t thread;

    clock_gettime( CLOCK_MONOTONIC, &app_start );
    mkdir( DATA_DIR, 0777 );
    /* Keep one previous run. A crash report may otherwise be mistaken for
     * the current session's fault long after that executable last ran. */
    rename( DATA_DIR "/wine.log", DATA_DIR "/wine-prev.log" );
    rename( DATA_DIR "/hang.log", DATA_DIR "/hang-prev.log" );
    rename( DATA_DIR "/crash.log", DATA_DIR "/crash-prev.log" );
    log_fd = open( DATA_DIR "/wine.log", O_WRONLY | O_CREAT | O_TRUNC, 0666 );
    if (log_fd < 0) return;
    if (!pthread_create( &thread, NULL, log_sync_thread, NULL )) pthread_detach( thread );
    if (pipe( fds ) || pthread_create( &thread, NULL, output_thread, (void *)(long)fds[0] ))
    {
        dup2( log_fd, 1 );  /* the log alone */
        dup2( log_fd, 2 );
    }
    else
    {
        pthread_detach( thread );
        /* never waited on: every program process writes into it (they have it as 1 and 2), and a pipe
         * nobody empties stops all of them and the desktop at once, wineserver among them (its log
         * lines); v00.61 froze that way, all quiet at the same second. A line that does not fit is lost. */
        fcntl( fds[1], F_SETFL, fcntl( fds[1], F_GETFL ) | O_NONBLOCK );
        output_read_fd = fds[0];
        dup2( fds[1], 1 );
        dup2( fds[1], 2 );
        close( fds[1] );
    }
    setvbuf( stdout, NULL, _IONBF, 0 );
    setvbuf( stderr, NULL, _IONBF, 0 );
}

/* (v01.65) The desktop's start, a line for each step in start.log, each on the disk before the next step: one that ended or
 * stood in between left nothing to tell where (its wine.log starts later, and the console is switched off then). The next
 * start finds that the last one never drew, and keeps the log as start-failed.log. WINEPS4_START_TRACE=0: none. */
static int start_log = -1;

void ps4_start_step( const char *step )
{
    char line[200];
    const int n = snprintf( line, sizeof(line), "%6.2f s  %s\n", app_seconds(), step );

    if (start_log < 0) return;
    if (write( start_log, line, n ) == n) fsync( start_log );
    if (strcmp( step, "first picture" )) return;
    close( start_log );
    start_log = -1;
}

static void open_start_log( void )
{
    char last[4096];
    ssize_t n = 0;
    int fd = open( DATA_DIR "/start.log", O_RDONLY );

    if (fd >= 0)
    {
        n = read( fd, last, sizeof(last) - 1 );
        close( fd );
    }
    last[n > 0 ? n : 0] = 0;
    if (n > 0 && !strstr( last, "first picture" ) && !strstr( last, "turned off" ))
    {
        rename( DATA_DIR "/start.log", DATA_DIR "/start-failed.log" );
        start_failed = 1;
    }
    start_log = open( DATA_DIR "/start.log", O_WRONLY | O_CREAT | O_TRUNC, 0666 );
    snprintf( last, sizeof(last), "WinePS4 v" WINEPS4_VERSION ", process %d, time %lld", (int)getpid(), (long long)time( NULL ) );
    ps4_start_step( last );
}

/* KEY=VALUE lines; '#' starts a comment */
static void load_env_file( void )
{
    char line[1024];
    FILE *f = fopen( DATA_DIR "/env.txt", "r" );

    if (!f) return;
    while (fgets( line, sizeof(line), f ))
    {
        char *eq, *end = line + strlen( line );
        while (end > line && (end[-1] == '\n' || end[-1] == '\r' || end[-1] == ' ')) *--end = 0;
        if (!line[0] || line[0] == '#' || !(eq = strchr( line, '=' ))) continue;
        *eq = 0;
        setenv( line, eq + 1, 1 );
        logf_( "wineps4: env %s=%s\n", line, eq + 1 );
    }
    fclose( f );
}

/* The console's name for Windows (port/ps4_net.c): its System Name (Settings > System > System
 * Information) as a computer name: letters, digits and '-', 15 at most (Windows' NetBIOS names) */
extern int sceSystemServiceParamGetString( int id, char *buffer, size_t size );

static void set_computer_name( void )
{
    char name[65] = "", out[16];
    size_t i, n = 0;

    if (sceSystemServiceParamGetString( 6 /* SYSTEM_NAME */, name, sizeof(name) )) name[0] = 0;
    for (i = 0; name[i] && n < sizeof(out) - 1; i++)
    {
        const char c = name[i];

        if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) out[n++] = c;
        else if (n && out[n - 1] != '-') out[n++] = '-';
    }
    while (n && out[n - 1] == '-') n--;
    out[n] = 0;
    setenv( "WINEPS4_HOSTNAME", n ? out : "PS4", 0 );  /* (env.txt may set it) */
    logf_( "wineps4: computer name %s\n", getenv( "WINEPS4_HOSTNAME" ) );
}

static unsigned long long copied_bytes;
static unsigned int copied_files;

static int copy_file( const char *from, const char *to, mode_t mode )
{
    /* (the desktop's heap: a static buffer was 1 MiB of every process's image, v00.72) */
    static char *buffer;
    char fresh[1100];
    int in, out, ok = 1;
    ssize_t n;

    if (!buffer && !(buffer = malloc( 1 << 20 ))) return 0;
    if ((in = open( from, O_RDONLY )) < 0) return 0;
    /* a copy from an earlier version may be read-only (the package's files are): replaced, not
     * written into (v00.14 could not update the prefix); the copy is the user's to change.
     * (v01.65) written under another name first: on a full disk the old file was gone and the new one cut off,
     * the registry's last good copy too */
    (void)mode;
    if (snprintf( fresh, sizeof(fresh), "%s.new~", to ) >= (int)sizeof(fresh) ||
        (out = open( fresh, O_WRONLY | O_CREAT | O_TRUNC, 0666 )) < 0)
    {
        close( in );
        return 0;
    }
    while ((n = read( in, buffer, 1 << 20 )) > 0)
    {
        if (write( out, buffer, n ) != n) { ok = 0; break; }
        copied_bytes += n;
    }
    if (n < 0) ok = 0;
    close( in );
    if (close( out )) ok = 0;
    if (ok && rename( fresh, to ))
    {
        unlink( to );  /* (a folder or a file that can't be replaced in place) */
        ok = !rename( fresh, to );
    }
    if (!ok) unlink( fresh );
    copied_files++;
    return ok;
}

static int copy_tree( const char *from, const char *to )
{
    DIR *dir;
    struct dirent *entry;
    int ok = 1;

    mkdir( to, 0777 );
    if (!(dir = opendir( from ))) return 0;
    while ((entry = readdir( dir )))
    {
        char src[1024], dst[1024];
        struct stat st;

        if (!strcmp( entry->d_name, "." ) || !strcmp( entry->d_name, ".." )) continue;
        snprintf( src, sizeof(src), "%s/%s", from, entry->d_name );
        snprintf( dst, sizeof(dst), "%s/%s", to, entry->d_name );
        if (stat( src, &st )) continue;
        if (S_ISDIR( st.st_mode )) ok &= copy_tree( src, dst );
        else if (!copy_file( src, dst, st.st_mode ))
        {
            logf_( "wineps4: could not copy %s: %s\n", src, strerror( errno ));
            ok = 0;
        }
    }
    closedir( dir );
    return ok;
}

/* system32's and syswow64's copies of the builtin DLLs are packaged once, in Wine's lib folders: the
 * package lists them as "system32/<name> <md5>" and "syswow64/<name> <md5>" (app/package.sh) and they are
 * copied from there (64-bit DLLs from x86_64-windows, 32-bit ones from i386-windows). Wine on the PS4 runs the
 * prefix's copy, so a copy is made again whenever the package's checksum for it changes (v00.98: the console
 * kept its first copies from November, and Wine fixes in DLLs such as windows.ui and dsound never reached it).
 * PREFIX_DIR/.wineps4-system32 holds the lines already copied. A file there that isn't Wine's own (a program
 * put its native DLL in system32) is left alone. */
#define SYSTEM32_DONE PREFIX_DIR "/.wineps4-system32"

static char *read_whole( const char *path )
{
    FILE *f = fopen( path, "r" );
    char *text;
    long size;

    if (!f) return NULL;
    fseek( f, 0, SEEK_END );
    size = ftell( f );
    fseek( f, 0, SEEK_SET );
    if (size < 0 || !(text = malloc( size + 2 ))) { fclose( f ); return NULL; }
    text[0] = '\n';  /* (so that every line is found as "\n<line>\n") */
    size = fread( text + 1, 1, size, f );
    text[size + 1] = 0;
    fclose( f );
    return text;
}

static int wine_builtin_or_missing( const char *path )
{
    char head[80];
    int fd = open( path, O_RDONLY ), n;

    if (fd < 0) return 1;
    n = read( fd, head, sizeof(head) );
    close( fd );
    /* (an empty file is no one's DLL: what the console kept of a copy it never finished writing, v01.32) */
    return n == 0 || (n >= 80 && !memcmp( head + 64, "Wine builtin DLL", 16 ));
}

/* missing, or empty (v01.32) */
static int missing_or_empty( const char *path )
{
    struct stat st;

    return stat( path, &st ) || (S_ISREG( st.st_mode ) && st.st_size == 0);
}

/* repair (v01.32, the C: drive mended): a DLL already copied for this version is looked at again, and copied
 * once more when it is missing or empty */
static int copy_system32_from_lib( int repair )
{
    char line[256], *done = read_whole( SYSTEM32_DONE );
    int ok = 1, told = 0;
    unsigned int copied = 0, kept = 0;
    FILE *list = fopen( WINE_APP_DIR "/system32-from-lib.txt", "r" ), *out;

    if (!list) { free( done ); return 0; }
    out = fopen( SYSTEM32_DONE ".tmp", "w" );
    while (fgets( line, sizeof(line), list ))
    {
        char src[512], dst[512], key[260], name[256];
        const char *lib = "x86_64-windows", *folder = "system32", *p = line;

        line[strcspn( line, "\r\n" )] = 0;
        if (!line[0]) continue;
        snprintf( key, sizeof(key), "\n%s\n", line );
        if (!strncmp( line, "syswow64/", 9 )) p = line + 9, lib = "i386-windows", folder = "syswow64";
        else if (!strncmp( line, "system32/", 9 )) p = line + 9;
        snprintf( name, sizeof(name), "%.*s", (int)strcspn( p, " " ), p );
        snprintf( src, sizeof(src), WINE_APP_DIR "/lib/wine/%s/%s", lib, name );
        snprintf( dst, sizeof(dst), PREFIX_DIR "/drive_c/windows/%s/%s", folder, name );
        if (done && strstr( done, key ) && !(repair && missing_or_empty( dst )))
        {
            if (out) fprintf( out, "%s\n", line );
            continue;
        }
        if (!wine_builtin_or_missing( dst ))
        {
            kept++;
            if (out) fprintf( out, "%s\n", line );
            continue;
        }
        if (!told++) ps4_shell_status( "updating Windows' DLLs from this version (once, up to a minute)" );
        if (!copy_file( src, dst, 0644 ))
        {
            logf_( "wineps4: could not copy %s: %s\n", src, strerror( errno ));
            ok = 0;
            continue;
        }
        copied++;
        if (out) fprintf( out, "%s\n", line );
    }
    fclose( list );
    free( done );
    if (out)
    {
        fflush( out );
        fsync( fileno( out ));
        fclose( out );
        rename( SYSTEM32_DONE ".tmp", SYSTEM32_DONE );
    }
    if (copied || kept)
        logf_( "wineps4: Windows' DLLs: %u copied from this version, %u of the user's own left in place\n",
               copied, kept );
    return ok;
}

/* Which prefix the console has: written once the copy is whole. A package with a newer one (v00.14:
 * the 32-bit side, syswow64) copies it over the old one; files the user added stay. */
#define PREFIX_VERSION "4 driver"
#define PREFIX_MARK    PREFIX_DIR "/.wineps4-prefix"

static int prefix_current( void )
{
    char line[64] = "";
    FILE *f = fopen( PREFIX_MARK, "r" );

    if (!f) return 0;
    if (!fgets( line, sizeof(line), f )) line[0] = 0;
    fclose( f );
    line[strcspn( line, "\r\n" )] = 0;
    return !strcmp( line, PREFIX_VERSION );
}

/* The C: drive mended at start (v01.32). A console whose prefix kept its mark but lost Windows' own files (deleted
 * over FTP, or never written out when the console was switched off during a freeze) started a Windows where
 * nothing ran: "wine: failed to open C:\windows\system32\wineboot.exe", exit code 0xc0000135, explorer.exe the
 * same, and the mark kept the prefix from being copied again (a v00.96 user's console). The files every start
 * needs are looked for as Wine finds them, through dosdevices/c:; when one is missing or empty, every file of the
 * package's prefix and every Wine DLL that is missing or empty is put back (nothing that is there is replaced: the
 * user's changes stay), and a missing or broken c: or z: link in dosdevices is made again (ntdll makes them only
 * with a new dosdevices folder). Settings > Diagnostics > C: drive check (WINEPS4_PREFIX_REPAIR=0: off). */
static const char *const prefix_key_files[] = {
    "windows/system32/ntdll.dll", "windows/system32/kernel32.dll", "windows/system32/kernelbase.dll",
    "windows/system32/user32.dll", "windows/system32/win32u.dll", "windows/system32/wow64.dll",
    "windows/system32/start.exe", "windows/system32/wineboot.exe", "windows/system32/explorer.exe",
    "windows/system32/services.exe", "windows/system32/rpcss.exe", "windows/system32/winedevice.exe",
    "windows/syswow64/ntdll.dll", "windows/syswow64/kernel32.dll", "windows/syswow64/kernelbase.dll",
};

/* what of the C: drive is missing (written to what), or 0 when it is whole */
static int prefix_broken( char *what, size_t size )
{
    const char *root = PREFIX_DIR "/dosdevices/c:";
    char path[512];
    struct stat st;
    size_t i;

    if (lstat( PREFIX_DIR "/dosdevices", &st ))
        root = PREFIX_DIR "/drive_c";  /* (no folder yet: ntdll makes it with both links) */
    else if (stat( root, &st ) || !S_ISDIR( st.st_mode ))
    {
        snprintf( what, size, "dosdevices/c:, the link to the C: drive" );
        return 1;
    }
    for (i = 0; i < sizeof(prefix_key_files) / sizeof(prefix_key_files[0]); i++)
    {
        snprintf( path, sizeof(path), "%s/%s", root, prefix_key_files[i] );
        if (missing_or_empty( path ))
        {
            snprintf( what, size, "C:/%s", prefix_key_files[i] );
            return 1;
        }
    }
    return 0;
}

/* the package's files that the C: drive is missing (or has empty), copied; what is there stays */
static int copy_tree_missing( const char *from, const char *to )
{
    DIR *dir;
    struct dirent *entry;
    int ok = 1;

    mkdir( to, 0777 );
    if (!(dir = opendir( from ))) return 0;
    while ((entry = readdir( dir )))
    {
        char src[1024], dst[1024];
        struct stat st, there;

        if (!strcmp( entry->d_name, "." ) || !strcmp( entry->d_name, ".." )) continue;
        snprintf( src, sizeof(src), "%s/%s", from, entry->d_name );
        snprintf( dst, sizeof(dst), "%s/%s", to, entry->d_name );
        if (stat( src, &st )) continue;
        if (S_ISDIR( st.st_mode ))
        {
            /* (into a folder only: a link the user made in its place is left, not followed) */
            if (!lstat( dst, &there ) && !S_ISDIR( there.st_mode )) continue;
            ok &= copy_tree_missing( src, dst );
        }
        else if (lstat( dst, &there ) || (S_ISREG( there.st_mode ) && there.st_size == 0 && st.st_size))
        {
            if (!copy_file( src, dst, st.st_mode ))
            {
                logf_( "wineps4: could not copy %s: %s\n", src, strerror( errno ));
                ok = 0;
            }
        }
    }
    closedir( dir );
    return ok;
}

/* dosdevices' c: and z: made again when missing (c: also when it leads nowhere); a folder that exists is never
 * gone into here, and unlink only ever removes the link itself */
static int mend_drive_links( void )
{
    static const struct { const char *link, *target; } links[] = {
        { PREFIX_DIR "/dosdevices/c:", "../drive_c" },
        { PREFIX_DIR "/dosdevices/z:", "/" },
    };
    struct stat st;
    size_t i;
    int made = 0;

    if (lstat( PREFIX_DIR "/dosdevices", &st ) || !S_ISDIR( st.st_mode )) return 0;
    for (i = 0; i < sizeof(links) / sizeof(links[0]); i++)
    {
        const int there = !lstat( links[i].link, &st );

        if (there && (i || S_ISDIR( st.st_mode ) || !stat( links[i].link, &st ))) continue;  /* (z: as the user left it) */
        if (there && unlink( links[i].link ))
        {
            logf_( "wineps4: the C: drive: could not remove the broken link %s: %s\n", links[i].link, strerror( errno ));
            continue;
        }
        if (symlink( links[i].target, links[i].link ))
            logf_( "wineps4: the C: drive: could not make %s: %s\n", links[i].link, strerror( errno ));
        else
        {
            logf_( "wineps4: the C: drive: made %s again (-> %s)\n", links[i].link, links[i].target );
            made++;
        }
    }
    return made;
}

static void mend_prefix( const char *what )
{
    const unsigned int files = copied_files;
    const unsigned long long bytes = copied_bytes;
    const time_t start = time( NULL );
    char still[320], notice[400];
    int ok, links;

    logf_( "wineps4: the C: drive is missing %s: putting back what is missing from the package (Settings > "
           "Diagnostics > C: drive check)\n", what );
    ps4_shell_status( "mending the C: drive: Windows' files were missing (up to a minute)" );
    ok = copy_tree_missing( WINE_APP_DIR "/prefix/drive_c", PREFIX_DIR "/drive_c" );
    ok &= copy_system32_from_lib( 1 );
    links = mend_drive_links();
    logf_( "wineps4: the C: drive: %u files put back, %llu MiB, in %ld s%s\n", copied_files - files,
           (copied_bytes - bytes) >> 20, (long)(time( NULL ) - start), ok ? "" : ", with errors (above)" );
    if (prefix_broken( still, sizeof(still) ))
    {
        logf_( "wineps4: the C: drive is still missing %s: is /data full? Settings > System > Remove WinePS4's "
               "files makes it again\n", still );
        ps4_shell_notice( "The C: drive is missing Windows' files and could not be mended (is /data full?): "
                          "Settings > System > Remove WinePS4's files makes it again" );
    }
    else
    {
        if (copied_files == files)
            snprintf( notice, sizeof(notice), "The C: drive's link was missing: made again" );
        else
            snprintf( notice, sizeof(notice), "The C: drive was missing Windows' files: %u put back from WinePS4's "
                      "package%s", copied_files - files, links ? ", and its link made again" : "" );
        ps4_shell_notice( notice );
    }
}

/* The prefix made by the PC's Wine build, without dosdevices/ (symbolic links cannot be packaged;
 * ntdll creates c: and z: when the folder is missing). system.reg is copied last, then the mark. */
static int registry_whole( const char *path );

/* (v01.65) how much of from's files to does not have yet: missing there, or of another size */
static unsigned long long tree_need( const char *from, const char *to )
{
    unsigned long long need = 0;
    struct dirent *entry;
    DIR *dir = opendir( from );

    if (!dir) return 0;
    while ((entry = readdir( dir )))
    {
        char src[1024], dst[1024];
        struct stat st, there;

        if (!strcmp( entry->d_name, "." ) || !strcmp( entry->d_name, ".." )) continue;
        snprintf( src, sizeof(src), "%s/%s", from, entry->d_name );
        snprintf( dst, sizeof(dst), "%s/%s", to, entry->d_name );
        if (stat( src, &st )) continue;
        if (S_ISDIR( st.st_mode )) need += tree_need( src, dst );
        else if (stat( dst, &there ) || there.st_size != st.st_size) need += st.st_size;
    }
    closedir( dir );
    return need;
}

static int setup_prefix( void )  /* 0: Windows can't start, and the screen says why */
{
    const char *space = getenv( "WINEPS4_SPACE_CHECK" );
    struct statvfs disk;
    unsigned long long room;
    time_t start;
    FILE *mark;

    if (prefix_current())
    {
        const char *check = getenv( "WINEPS4_PREFIX_REPAIR" );
        char what[320];

        if ((!check || strcmp( check, "0" )) && prefix_broken( what, sizeof(what) )) mend_prefix( what );
        else copy_system32_from_lib( 0 );  /* (those of Wine's DLLs this version changed) */
        return 1;
    }
    /* (v01.65) The first start copies 1.2 GB. On a nearly full disk it stopped in the middle, Windows started without its
     * registry, and every start copied it all again; nothing said so. What is there already counts: a second try needs
     * only the rest. (WINEPS4_SPACE_CHECK=0: no look) */
    if ((!space || strcmp( space, "0" )) && !statvfs( "/data", &disk ) && disk.f_blocks &&
        (room = (unsigned long long)disk.f_bavail * disk.f_frsize) < (1536ull << 20))
    {
        const unsigned long long need = tree_need( WINE_APP_DIR "/prefix/drive_c", PREFIX_DIR "/drive_c" ) +
                                        tree_need( WINE_APP_DIR "/lib/wine/x86_64-windows", PREFIX_DIR "/drive_c/windows/system32" ) +
                                        tree_need( WINE_APP_DIR "/lib/wine/i386-windows", PREFIX_DIR "/drive_c/windows/syswow64" ) +
                                        (64ull << 20);

        logf_( "wineps4: %llu MiB free on the disk, Windows' files need up to %llu MiB more\n", room >> 20, need >> 20 );
        if (room < need)
        {
            char text[200];

            snprintf( text, sizeof(text), "did not start: its files need %llu MB more free space on the PS4. Free some and start "
                      "WinePS4 again", (need - room + 999999) / 1000000 );
            ps4_shell_status( text );
            return 0;
        }
    }
    logf_( "wineps4: copying the prefix (" PREFIX_VERSION ") from " WINE_APP_DIR "/prefix\n" );
    ps4_shell_status( "copying its files (first start of a version that has new ones, about a minute)" );
    start = time( NULL );
    mkdir( PREFIX_DIR, 0777 );
    if (!copy_tree( WINE_APP_DIR "/prefix/drive_c", PREFIX_DIR "/drive_c" ) || !copy_system32_from_lib( 0 ) ||
        !copy_file( WINE_APP_DIR "/prefix/user.reg", PREFIX_DIR "/user.reg", 0644 ) ||
        !copy_file( WINE_APP_DIR "/prefix/userdef.reg", PREFIX_DIR "/userdef.reg", 0644 ) ||
        !copy_file( WINE_APP_DIR "/prefix/.update-timestamp", PREFIX_DIR "/.update-timestamp", 0644 ) ||
        !copy_file( WINE_APP_DIR "/prefix/system.reg", PREFIX_DIR "/system.reg", 0644 ))
    {
        logf_( "wineps4: the prefix copy had errors (%s)\n", strerror( errno ) );
        if (!registry_whole( PREFIX_DIR "/system.reg" ))  /* (v01.65: no Windows without it) */
        {
            ps4_shell_status( "did not start: its files could not all be copied. Is the PS4's disk full? Free some space and start WinePS4 again" );
            return 0;
        }
    }
    else if ((mark = fopen( PREFIX_MARK, "w" )))
    {
        fprintf( mark, "%s\n", PREFIX_VERSION );
        fclose( mark );
    }
    logf_( "wineps4: copied %u files, %llu MiB in %ld s\n", copied_files, copied_bytes >> 20,
           (long)(time( NULL ) - start) );
    return 1;
}

/* The registry's files whole at every start (v00.87). wineserver writes each to a temporary file and renames it
 * over the old one, and the PS4 kept the rename but not what was written when it was restarted by hand after a
 * freeze: v00.86's system.reg had 0 bytes, Wine called the prefix "a 32-bit installation" and every program,
 * wineboot and explorer too, ended at once with exit code 1. wineserver now syncs the file before renaming it
 * (Wine's server/registry.c); and here, before wineserver starts, a file that isn't a Wine registry is put back
 * from its copy of the last start whose file was whole (<name>.last-good), else from the package's prefix (what
 * programs wrote only there is then lost); a whole file becomes the copy. */
static int registry_whole( const char *path )
{
    static const char magic[] = "WINE REGISTRY Version 2";
    char head[sizeof(magic) - 1];
    struct stat st;
    int fd, ok;

    if (stat( path, &st ) || st.st_size < (off_t)sizeof(head) + 16) return 0;
    if ((fd = open( path, O_RDONLY )) < 0) return 0;
    ok = read( fd, head, sizeof(head) ) == (ssize_t)sizeof(head) && !memcmp( head, magic, sizeof(head) );
    close( fd );
    return ok;
}

/* (v00.96) May this process write its FS base itself (wrfsbase, no system call)? Every call from a 32-bit
 * program's code into Wine's Unix side sets FS twice through sysarch (dlls/ntdll/unix/signal_x86_64.c, the
 * __PS4_WINE__ paths): ~70% of DXVK's busiest thread in GTA San Andreas (v00.95's Code profile). Linux's Wine
 * uses wrfsbase when the kernel allows it (CR4.FSGSBASE); whether the PS4's does: CPUID 7 EBX bit 0 says the
 * CPU has it, a SIGILL from rdfsbase says the kernel didn't turn it on. Only logged for now. */
static volatile int fsgsbase_faulted;

static void fsgsbase_ill( int sig, siginfo_t *info, void *context )
{
    ucontext_t *uc = context;
    (void)sig; (void)info;
    fsgsbase_faulted = 1;
    uc->uc_mcontext.mc_rip += 5;  /* (rdfsbase %rax: f3 48 0f ae c0) */
}

static void probe_fsgsbase( void )
{
    unsigned int a = 7, b, c = 0, d;
    unsigned long value = 0;
    void *base = NULL;
    struct sigaction sa, old_ill, old_segv;

    __asm__ volatile( "cpuid" : "+a" (a), "=b" (b), "+c" (c), "=d" (d) );
    memset( &sa, 0, sizeof(sa) );
    sa.sa_sigaction = fsgsbase_ill;
    sa.sa_flags = SA_SIGINFO;
    sigemptyset( &sa.sa_mask );
    sigaction( SIGILL, &sa, &old_ill );
    sigaction( SIGSEGV, &sa, &old_segv );
    fsgsbase_faulted = 0;
    __asm__ volatile( ".byte 0xf3,0x48,0x0f,0xae,0xc0" : "=a" (value) : "a" (0ul) : "memory" );
    sigaction( SIGILL, &old_ill, NULL );
    sigaction( SIGSEGV, &old_segv, NULL );
    sysarch( 128 /* AMD64_GET_FSBASE */, &base );
    logf_( "wineps4: FSGSBASE: the CPU %s it (CPUID 7 EBX %#x); rdfsbase %s (%#lx; sysarch says %p)\n",
           (b & 1) ? "has" : "lacks", b, fsgsbase_faulted ? "faulted: the kernel keeps it off" :
           (value == (unsigned long)base ? "works" : "ran but read another value"), value, base );
}

static void check_registry( void )
{
    unlink( DATA_DIR "/gpu-ended" );  /* (v00.90: no GPU program has ended in this session yet: port/ps4_wine_port.c) */
    static const char *const files[] = { "system.reg", "user.reg", "userdef.reg" };
    unsigned int i;

    if (!prefix_current()) return;  /* (a prefix being copied: setup_prefix's files) */
    for (i = 0; i < sizeof(files) / sizeof(files[0]); i++)
    {
        char path[256], last[256], package[256];

        snprintf( path, sizeof(path), PREFIX_DIR "/%s", files[i] );
        snprintf( last, sizeof(last), PREFIX_DIR "/%s.last-good", files[i] );
        snprintf( package, sizeof(package), WINE_APP_DIR "/prefix/%s", files[i] );
        if (registry_whole( path ))
        {
            if (copy_file( path, last, 0644 ) && registry_whole( last )) continue;
            logf_( "wineps4: registry: could not keep a copy of %s\n", files[i] );
            continue;
        }
        if (registry_whole( last ) && copy_file( last, path, 0644 ) && registry_whole( path ))
            logf_( "wineps4: registry: %s was not whole (the PS4 restarted while it was being saved): put back "
                   "from the last start's copy\n", files[i] );
        else if (copy_file( package, path, 0644 ) && registry_whole( path ))
            logf_( "wineps4: registry: %s was not whole and had no copy: the package's put back (what programs "
                   "had written only there is gone; install them again if they need it)\n", files[i] );
        else
            logf_( "wineps4: registry: %s is not whole and could not be put back\n", files[i] );
    }
}

/* --- Programs: a process each -------------------------------------------------------------------
 * The desktop starts /app0/wineps4.bin for a program (WINEPS4_PROGRAM is in the desktop's
 * environment, so every process it starts has it); Wine's CreateProcess starts it too
 * (WINESERVERSOCKET). Either way it runs the program and ends; the desktop learns how from wait4. */

extern int ps4_program_process;
extern int ps4_desktop_process;
extern int ps4_wineserver_stopped;
extern void ps4_start_wineserver_listening( void );

/* The lifeline: a pipe whose write end only the desktop holds (close-on-exec), its read end
 * inherited by every process started from it, and theirs (WINEPS4_LIFELINE = its number). Nothing is
 * ever written: the read returns when the desktop has ended, however it ended (closed from the PS4
 * menu, crashed), and the process ends at once. Left running, a program kept its direct memory and
 * its CPU time after the app was closed (a stuck wineboot spun on a core: a slow PS4, then a kernel
 * panic). */
static void make_lifeline( void )
{
    char value[16];
    int fds[2];

    if (pipe( fds ))
    {
        logf_( "wineps4: no lifeline pipe: %s\n", strerror( errno ) );
        return;
    }
    fcntl( fds[1], F_SETFD, FD_CLOEXEC );
    snprintf( value, sizeof(value), "%d", fds[0] );
    setenv( "WINEPS4_LIFELINE", value, 1 );
}

static void *lifeline_thread( void *arg )
{
    const int fd = (int)(long)arg;
    sigset_t set;
    char c;

    sigfillset( &set );
    pthread_sigmask( SIG_BLOCK, &set, NULL );
    while (read( fd, &c, 1 ) == -1 && errno == EINTR) ;
    ps4_process_exit_now( 1 );  /* (nothing that may lock: the other threads may hold anything) */
}

static void watch_lifeline( void )
{
    const char *value = getenv( "WINEPS4_LIFELINE" );
    pthread_attr_t attr;
    pthread_t thread;
    int fd;

    if (!value || (fd = atoi( value )) <= 2 || fcntl( fd, F_GETFD ) == -1)
    {
        logf_( "wineps4: process %d: no lifeline (%s)\n", (int)getpid(), value ? value : "not set" );
        return;
    }
    fcntl( fd, F_SETFD, 0 );  /* (kept across exec: the processes it starts watch it too) */
    pthread_attr_init( &attr );
    pthread_attr_setstacksize( &attr, 64 << 10 );
    if (pthread_create( &thread, &attr, lifeline_thread, (void *)(long)fd ))
        logf_( "wineps4: process %d: lifeline thread did not start\n", (int)getpid() );
    else pthread_detach( thread );
    pthread_attr_destroy( &attr );
}

static volatile int wine_ready;  /* the prefix is in place and wineserver listens */
static volatile int wine_booted; /* wineboot has run (services.exe started), or gave up */
static volatile int desktop_up;  /* explorer.exe has made the Windows desktop, ended, or gave up */
static volatile int boot_pid = -1, explorer_pid = -1;

extern pthread_mutex_t ps4_spawn_lock;
extern int ps4_spawn_broker_start( void );
extern int ps4_local_spawn( char *const argv[], char *const envp[], int fd0, int fd1, int fd2, int server_fd );
extern int ps4_local_kill_all( void );
extern int ps4_outside_end_all( void );
extern int ps4_ending;
extern void ps4_local_kill( int pid );
extern int ps4_local_child( int argc, char **argv );
extern int ps4_local_child_setup( int outside, int *argc_out, char ***argv_out );
extern void ps4_sections_init( void );  /* (port/ps4_wine_vm.c) */
extern int ps4_outside_child( int pid );
extern long ps4_budget_id( void );

static int local_child;  /* this program process is a local process (the PS4 started it) */

/* the desktop's children that have not been collected yet (the reaper's) */
#define MAX_CHILDREN 256
static pthread_mutex_t children_lock = PTHREAD_MUTEX_INITIALIZER;
static int children[MAX_CHILDREN], child_count;

/* (image: its program, for the kernel's view of the app's threads) */
void ps4_child_started( int pid, const char *image )
{
    pthread_mutex_lock( &children_lock );
    if (child_count < MAX_CHILDREN) children[child_count++] = pid;
    ps4_heartbeat_child( pid, image ? image : "" );
    pthread_mutex_unlock( &children_lock );
}

static void child_ended( int pid )
{
    int i;

    pthread_mutex_lock( &children_lock );
    for (i = 0; i < child_count; i++)
        if (children[i] == pid)
        {
            children[i] = children[--child_count];
            break;
        }
    ps4_heartbeat_child( pid, NULL );
    pthread_mutex_unlock( &children_lock );
}

static int children_left( void )
{
    int n;

    pthread_mutex_lock( &children_lock );
    n = child_count;
    pthread_mutex_unlock( &children_lock );
    return n;
}

int ps4_wine_ready( void ) { return wine_ready && wine_booted && desktop_up; }

/* a program process has ended (the reaper's wait, or a local process's socket) */
static void process_gone( int pid, int code )
{
    child_ended( pid );
    if (pid == boot_pid) wine_booted = 1;
    else if (pid == explorer_pid) explorer_pid = -1;  /* (a program's first window starts another) */
    else ps4_shell_program_exited( pid, code );
}

/* a local process has ended, with its exit code (-1: it ended without telling one); with the app's direct memory
 * free then, in all and its largest run (v00.72's session: whether what programs leave is lost or only cut
 * in pieces) */
extern unsigned long long ps4_vm_direct_total_free( void );
int32_t sceKernelAvailableDirectMemorySize( off_t start, off_t end, size_t align, off_t *start_out, size_t *size_out );
size_t sceKernelGetDirectMemorySize( void );

void ps4_process_ended( int pid, int code )
{
    char name[32], what[48] = "", memory[96] = "";
    size_t run = 0;
    off_t at = 0;

    if (ps4_child_name( pid, name, sizeof(name) ) && name[0]) snprintf( what, sizeof(what), " (%s)", name );
    if (!sceKernelAvailableDirectMemorySize( 0, sceKernelGetDirectMemorySize(), 0x4000, &at, &run ))
        snprintf( memory, sizeof(memory), "; direct memory %llu MiB free, the largest run %zu MiB",
                  ps4_vm_direct_total_free() >> 20, run >> 20 );
    if (code == -1) logf_( "wineps4: process %d%s ended (no exit code)%s\n", pid, what, memory );
    else logf_( "wineps4: process %d%s ended (exit code %d)%s\n", pid, what, code, memory );
    process_gone( pid, code );
}

/* Starts /app0/wineps4.bin for args (a Unix path or Windows command line, then its arguments), with
 * extra_env's KEY=VALUE strings (a NULL-terminated list, or NULL) added to the environment, each in
 * place of the desktop's own value of that key, or with whole_env's and nothing else (v01.65, from a thread:
 * the desktop's own may change meanwhile): its pid, or -1. A local process of the app; where the
 * PS4 refuses that, forked (the child only execs: the desktop has threads, nothing that may lock after
 * fork). */
static int launch( char *const args[], char *const extra_env[], char *const whole_env[] )
{
    extern char **environ;
    char *argv[66], **envp = environ;
    int argc = 0, pid, count = 0, extra = 0, local, i, j;

    argv[argc++] = (char *)"/app0/wineps4.bin";
    while (args[argc - 1] && argc < 65) argv[argc] = args[argc - 1], argc++;
    argv[argc] = NULL;
    if (!wine_ready)
    {
        errno = EAGAIN;
        return -1;
    }
    if (whole_env) envp = (char **)whole_env;
    else if (extra_env && extra_env[0])
    {
        int n = 0;

        while (environ[count]) count++;
        while (extra_env[extra]) extra++;
        if (!(envp = malloc( (count + extra + 1) * sizeof(*envp) ))) return -1;
        for (i = 0; i < count; i++)  /* (the desktop's, less the keys extra_env gives) */
        {
            const char *eq = strchr( environ[i], '=' );
            const size_t len = eq ? (size_t)(eq - environ[i]) + 1 : strlen( environ[i] );

            for (j = 0; j < extra; j++) if (!strncmp( extra_env[j], environ[i], len )) break;
            if (j == extra) envp[n++] = environ[i];
        }
        for (j = 0; j < extra; j++) envp[n++] = extra_env[j];
        envp[n] = NULL;
    }
    pthread_mutex_lock( &ps4_spawn_lock );
    local = ps4_local_spawn( argv, envp, -1, 1, 2, -1 );
    if (local != -ENOSYS) pid = local < 0 ? -1 : local;
    else if ((pid = fork()) == 0)
    {
        execve( argv[0], argv, envp );
        _exit( 127 );  /* (the kernel's exit: not ps4-kit's, which would close the app) */
    }
    else if (pid > 0) ps4_child_started( pid, args[0] );
    pthread_mutex_unlock( &ps4_spawn_lock );
    if (envp != environ && envp != whole_env) free( envp );
    if (local < 0 && local != -ENOSYS) errno = -local;
    if (pid > 0)
        logf_( "wineps4: started %s (%s %d)\n", args[0], local == -ENOSYS ? "forked process" :
               ps4_outside_child( pid ) ? "outside the PS4's 7, process" : "local process", pid );
    return pid;
}

int ps4_launch_program( char *const args[] )
{
    return launch( args, NULL, NULL );
}

/* (v01.23) The same with environment variables for this program only (the Library's Start without
 * Steam: the folder of gbe_fork's steam_api, the game's appid) */
int ps4_launch_program_env( char *const args[], char *const env[] )
{
    return launch( args, env, NULL );
}

int ps4_launch_program_whole( char *const args[], char *const env[] )
{
    return launch( args, NULL, env );
}

/* Before the desktop ends or restarts: the wineserver kills every Windows process it knows, the
 * system every local process, the desktop every child it has left (the ones that never got to the
 * wineserver too), and this waits (3 s at most) for all of them to be gone */
void ps4_end_programs( void )
{
    extern int ps4_ended_count, ps4_end_done;
    const struct ps4_input_record record = { PS4_INPUT_END_PROGRAMS };
    int i, waited, total, locals, outside, locked;

    if (!wine_ready) return;
    __atomic_store_n( &ps4_ending, 1, __ATOMIC_SEQ_CST );
    outside = ps4_outside_end_all();  /* (v01.64: first, their memory lets the others end) */
    if (__atomic_load_n( &ps4_wineserver_stopped, __ATOMIC_SEQ_CST ))
        logf_( "wineps4: wineserver has stopped\n" );
    else if (!ps4_server_input( &record ))
        logf_( "wineps4: could not ask wineserver to end the programs\n" );
    else
    {
        for (waited = 0; waited < 100 && !__atomic_load_n( &ps4_end_done, __ATOMIC_ACQUIRE ); waited++) usleep( 10000 );
        if (!ps4_end_done) logf_( "wineps4: wineserver did not end the programs\n" );
        else logf_( "wineps4: wineserver ended %d processes\n", ps4_ended_count );
    }
    /* (none starts from here on. v01.64: a start that stands doesn't hold this up; ps4_ending refuses the next) */
    for (waited = 0; (locked = !pthread_mutex_trylock( &ps4_spawn_lock )) == 0 && waited < 200; waited++) usleep( 10000 );
    if (!locked) logf_( "wineps4: a program's start stands: closing without it\n" );
    locals = ps4_local_kill_all();
    pthread_mutex_lock( &children_lock );
    total = child_count;
    for (i = 0; i < child_count; i++) kill( children[i], SIGKILL );
    pthread_mutex_unlock( &children_lock );
    /* (v01.64: 10 s, 3 before. The PS4 can't close an app one of whose processes still ends, and says so for ever) */
    /* (v01.65: a standing start as well. Its lock is looked at first: what it started is counted before that comes free) */
    for (waited = 0; waited < 1000 && ((!locked && !(locked = !pthread_mutex_trylock( &ps4_spawn_lock ))) || children_left()); waited++)
        usleep( 10000 );
    if (children_left()) logf_( "wineps4: %d of %d processes still there after 10 s\n", children_left(), total );
    else logf_( "wineps4: all %d processes ended (%d local, %d outside first) in %d ms\n", total + outside, locals, outside, waited * 10 );
    usleep( 200000 );  /* (the log's thread writes it out) */
}

/* The prefix's .update-timestamp says "disable": wineboot then never redoes the prefix's setup
 * from wine.inf (the package's wine.inf has another date than the PC's, which made the prefix) */
static void disable_prefix_update( void )
{
    char line[16] = "";
    FILE *f = fopen( PREFIX_DIR "/.update-timestamp", "r" );

    if (f)
    {
        if (!fgets( line, sizeof(line), f )) line[0] = 0;
        fclose( f );
    }
    if (!strncmp( line, "disable", 7 )) return;
    if ((f = fopen( PREFIX_DIR "/.update-timestamp", "w" )))
    {
        fputs( "disable\n", f );
        fclose( f );
    }
}

/* What Windows starts by itself, trimmed. The PS4 runs 7 processes of an app at most (local
 * processes: ps4_spawn_desk.c), and every start of the app waited for each of these (about a second
 * a process):
 *  - services the prefix starts with Windows (Start 2) that start here only when something asks for
 *    them (3): Eventlog (an svchost.exe), PlugPlay (plugplay.exe) and NDIS (a network driver). They
 *    took 2 of the 7 (v00.43: a second Window test found no room for its explorer.exe). nsiproxy (the
 *    network tables: interfaces, TCP) was one of them until its Unix half was built (v00.52): it
 *    starts with Windows again, in MountMgr's winedevice.exe (their group); nsi.dll only opens it.
 *  - the root device of a driver that isn't built in, winebth: services.exe starts the driver of every
 *    root device whatever its Start, a winedevice.exe each that failed (c0000135); without its Service
 *    value it is left alone. winebus was one too until it had the PS4's controllers (v00.72): its
 *    Service value comes back (startup_line_edits). It keeps a winedevice.exe of its own, as upstream
 *    (its group, WinePlugPlay): a controller driver that stood would have held MountMgr's drives with it
 *    (that process starts outside the 7, on the small image).
 *  - winemenubuilder.exe, which wineboot runs from RunServices (menu entries for Linux desktops; it
 *    failed too, c0000135).
 * services.exe and MountMgr (the drives) stay. Done on the registry file before wineserver loads it,
 * every start (a new prefix copy has them again); written only when an edit applied. */
struct reg_edit
{
    const char *key;   /* as in the file: backslashes doubled */
    const char *from;  /* the start of one of the key's lines */
    const char *to;    /* what it starts with instead (as long), or NULL: the line goes */
    const char *name;  /* for the log */
};

static const struct reg_edit startup_edits[] =
{
    { "System\\\\ControlSet001\\\\Services\\\\Eventlog", "\"Start\"=dword:00000002", "\"Start\"=dword:00000003", "Eventlog" },
    { "System\\\\ControlSet001\\\\Services\\\\PlugPlay", "\"Start\"=dword:00000002", "\"Start\"=dword:00000003", "PlugPlay" },
    { "System\\\\ControlSet001\\\\Services\\\\NDIS", "\"Start\"=dword:00000002", "\"Start\"=dword:00000003", "NDIS" },
    { "System\\\\ControlSet001\\\\Enum\\\\ROOT\\\\WINE\\\\WINEBTH", "\"Service\"=\"winebth\"", NULL, "winebth" },
    { "Software\\\\Microsoft\\\\Windows\\\\CurrentVersion\\\\RunServices", "\"winemenubuilder\"=", NULL, "winemenubuilder" },
};

/* what earlier versions trimmed, back as the prefix has it */
static const struct reg_edit startup_restore_edits[] =
{
    { "System\\\\ControlSet001\\\\Services\\\\nsiproxy", "\"Start\"=dword:00000003", "\"Start\"=dword:00000002", "nsiproxy" },
};

/* the same, for every key whose name starts with the key's: a program's services (their names carry
 * its version). Chrome's updater, left by an installer that did not finish, started 3-4 processes at
 * every start of Windows (v00.48/49): on demand now, as Chrome's installer asks for it. */
static const struct reg_edit startup_prefix_edits[] =
{
    { "System\\\\ControlSet001\\\\Services\\\\GoogleUpdater", "\"Start\"=dword:00000002", "\"Start\"=dword:00000003", "GoogleUpdater" },
};

/* lines a key must have, as a whole (any length): the one starting with "from" replaced by "to", or "to"
 * added when the key has none (v00.72: the PS4's controllers through winebus) */
static const struct reg_edit startup_line_edits[] =
{
    { "System\\\\ControlSet001\\\\Enum\\\\ROOT\\\\WINE\\\\WINEBUS", "\"Service\"=", "\"Service\"=\"winebus\"", "winebus" },
};

/* one such line edit in text (allocated: may be moved, *size its length): whether it changed it */
static int apply_reg_line( char **text, size_t *size, const struct reg_edit *edit )
{
    const size_t from_len = strlen( edit->from ), to_len = strlen( edit->to );
    char header[160], *start, *line, *end, *next, *grown;
    size_t at, gone = 0;

    snprintf( header, sizeof(header), "\n[%s]", edit->key );
    if (!(start = strstr( *text, header ))) return 0;
    start += strlen( header );
    if (!(end = strstr( start, "\n[" ))) end = *text + *size;
    for (line = start; (line = memchr( line, '\n', end - line )); line++)
        if (!strncmp( line + 1, edit->from, from_len )) break;
    if (line)
    {
        next = memchr( line + 1, '\n', *text + *size - (line + 1) );
        gone = (next ? next : *text + *size) - (line + 1);
        if (gone == to_len && !memcmp( line + 1, edit->to, to_len )) return 0;  /* (already so) */
        at = line + 1 - *text;
    }
    else  /* after the key's header line (its time stamp) and its #time line */
    {
        if (!(line = memchr( start, '\n', end - start ))) return 0;
        if (!strncmp( line + 1, "#time=", 6 ) && (next = memchr( line + 1, '\n', end - (line + 1) ))) line = next;
        at = line + 1 - *text;
        if (!(grown = realloc( *text, *size + to_len + 2 ))) return 0;
        *text = grown;
        memmove( *text + at + to_len + 1, *text + at, *size - at + 1 );
        memcpy( *text + at, edit->to, to_len );
        (*text)[at + to_len] = '\n';
        *size += to_len + 1;
        return 1;
    }
    if (!(grown = realloc( *text, *size + to_len + 1 ))) return 0;
    *text = grown;
    memmove( *text + at + to_len, *text + at + gone, *size - (at + gone) + 1 );
    memcpy( *text + at, edit->to, to_len );
    *size = *size - gone + to_len;
    return 1;
}

/* one edit of the registry file's text (*size: its length): whether it applied */
static int apply_reg_edit( char *text, size_t *size, const struct reg_edit *edit )
{
    const size_t from_len = strlen( edit->from );
    char header[160], *line, *end;

    snprintf( header, sizeof(header), "\n[%s]", edit->key );
    if (!(line = strstr( text, header ))) return 0;
    line += strlen( header );
    if (!(end = strstr( line, "\n[" ))) end = text + *size;  /* (the key's lines end at the next key) */
    for (; (line = memchr( line, '\n', end - line )); line++)
    {
        if (strncmp( line + 1, edit->from, from_len )) continue;
        if (edit->to) memcpy( line + 1, edit->to, from_len );
        else  /* from its newline to the next one */
        {
            char *next = memchr( line + 1, '\n', text + *size - (line + 1) );
            const size_t gone = (next ? next : text + *size) - line;

            memmove( line, line + gone, text + *size - (line + gone) + 1 );
            *size -= gone;
        }
        return 1;
    }
    return 0;
}

/* an edit (its "to" as long as its "from") in every key starting with edit->key: how many */
static int apply_reg_edit_all( char *text, size_t size, const struct reg_edit *edit )
{
    const size_t from_len = strlen( edit->from );
    char header[160], *at = text, *line, *end;
    int count = 0;

    snprintf( header, sizeof(header), "\n[%s", edit->key );
    while ((at = strstr( at, header )))
    {
        line = at + strlen( header );
        if (!(end = strstr( line, "\n[" ))) end = text + size;
        for (; (line = memchr( line, '\n', end - line )); line++)
            if (!strncmp( line + 1, edit->from, from_len ))
            {
                memcpy( line + 1, edit->to, from_len );
                count++;
                break;
            }
        at = end;
    }
    return count;
}

/* (v01.57) The version of Visual C++'s 14 runtime Wine says it has: 14.42.34433 in Wine 11.0, 14.51.36247 since. The
 * launcher of an Unreal Engine 5.6 game asks for 14.42.34438 and stops with exit code 9001 below it. A prefix keeps the
 * keys it was made with (disable_prefix_update), so the new ones are written here, but only over Wine's own old ones:
 * the keys of a runtime the user installed stay. */
static int update_vc_runtime( char **text, size_t *size )
{
    static const char *const keys[] =
    {
        "Software\\\\Microsoft\\\\VisualStudio\\\\14.0\\\\VC\\\\Runtimes\\\\x64",
        "Software\\\\Wow6432Node\\\\Microsoft\\\\VisualStudio\\\\14.0\\\\VC\\\\Runtimes\\\\x64",
        "Software\\\\Wow6432Node\\\\Microsoft\\\\VisualStudio\\\\14.0\\\\VC\\\\Runtimes\\\\x86",
    };
    static const char *const old[] = { "\n\"Bld\"=dword:00008681\n", "\n\"Minor\"=dword:0000002a\n", "\n\"Version\"=\"14.42.34433.0\"\n" };
    static const char *const now[][2] =
    {
        { "\"Bld\"=", "\"Bld\"=dword:00008d97" },
        { "\"Minor\"=", "\"Minor\"=dword:00000033" },
        { "\"Version\"=", "\"Version\"=\"14.51.36247.00\"" },
    };
    unsigned int i, k;
    int count = 0;

    for (i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
    {
        char header[160], *key, *end, *line;
        int wines = 1;

        snprintf( header, sizeof(header), "\n[%s]", keys[i] );
        if (!(key = strstr( *text, header ))) continue;
        end = strstr( key + 1, "\n[" );
        for (k = 0; k < 3; k++)
            if (!(line = strstr( key, old[k] )) || (end && line > end)) wines = 0;
        if (!wines) continue;
        for (k = 0; k < 3; k++)
        {
            const struct reg_edit edit = { keys[i], now[k][0], now[k][1], NULL };
            apply_reg_line( text, size, &edit );
        }
        count++;
    }
    return count;
}

static void trim_windows_startup( void )
{
    int vc = 0;
    char *text, demand[128] = "", off[128] = "", back[128] = "";
    unsigned int i;
    size_t len;
    long size;
    FILE *f = fopen( PREFIX_DIR "/system.reg", "rb" );

    if (!f) return;
    fseek( f, 0, SEEK_END );
    size = ftell( f );
    fseek( f, 0, SEEK_SET );
    if (size <= 0 || !(text = malloc( size + 1 )))
    {
        fclose( f );
        return;
    }
    if (fread( text, 1, size, f ) != (size_t)size) size = 0;
    fclose( f );
    len = size > 0 ? size : 0;
    text[len] = 0;
    for (i = 0; len && i < sizeof(startup_edits) / sizeof(startup_edits[0]); i++)
        if (apply_reg_edit( text, &len, &startup_edits[i] ))
        {
            strcat( startup_edits[i].to ? demand : off, " " );
            strcat( startup_edits[i].to ? demand : off, startup_edits[i].name );
        }
    for (i = 0; len && i < sizeof(startup_prefix_edits) / sizeof(startup_prefix_edits[0]); i++)
        if (apply_reg_edit_all( text, len, &startup_prefix_edits[i] ) && strlen( demand ) < sizeof(demand) - 40)
        {
            strcat( demand, " " );
            strcat( demand, startup_prefix_edits[i].name );
        }
    for (i = 0; len && i < sizeof(startup_restore_edits) / sizeof(startup_restore_edits[0]); i++)
        if (apply_reg_edit( text, &len, &startup_restore_edits[i] ))
        {
            strcat( back, " " );
            strcat( back, startup_restore_edits[i].name );
        }
    for (i = 0; len && i < sizeof(startup_line_edits) / sizeof(startup_line_edits[0]); i++)
        if (apply_reg_line( &text, &len, &startup_line_edits[i] ) && strlen( back ) < sizeof(back) - 40)
        {
            strcat( back, " " );
            strcat( back, startup_line_edits[i].name );
        }
    /* (v01.01) One winedevice.exe for Windows' drivers: winebus (the controllers) joins MountMgr's group (the
     * drives, nsiproxy), and Wine's service manager starts a group's drivers in one process. Each winedevice.exe
     * outside the 7 cost 100-128 MiB of the pool those processes share (v00.99: 103 and 128). A controller
     * driver that stood would hold the drives with it (why it had its own since v00.72): WINEPS4_ONE_DRIVER_HOST=0
     * in env.txt puts it back in its own group, WinePlugPlay. */
    {
        const char *one = getenv( "WINEPS4_ONE_DRIVER_HOST" );
        const struct reg_edit group =
        {
            "System\\\\ControlSet001\\\\Services\\\\winebus", "\"Group\"=",
            one && !strcmp( one, "0" ) ? "\"Group\"=\"WinePlugPlay\"" : "\"Group\"=\"System Bus Extender\"",
            one && !strcmp( one, "0" ) ? "winebus's own driver process" : "winebus with MountMgr's drivers"
        };
        if (len && apply_reg_line( &text, &len, &group ) && strlen( back ) < sizeof(back) - 40)
        {
            strcat( back, " " );
            strcat( back, group.name );
        }
    }
    if (len) vc = update_vc_runtime( &text, &len );
    if ((demand[0] || off[0] || back[0] || vc) && (f = fopen( PREFIX_DIR "/system.reg.new", "wb" )))
    {
        const int ok = fwrite( text, 1, len, f ) == len;
        if (!fclose( f ) && ok && !rename( PREFIX_DIR "/system.reg.new", PREFIX_DIR "/system.reg" ))
        {
            if (demand[0]) logf_( "wineps4: Windows services that start only when asked for now:%s\n", demand );
            if (off[0]) logf_( "wineps4: no longer started with Windows:%s\n", off );
            if (back[0]) logf_( "wineps4: started with Windows again:%s\n", back );
            if (vc) logf_( "wineps4: Visual C++'s runtime: %d registry keys say 14.51.36247 now (14.42.34433 before)\n", vc );
        }
    }
    free( text );
}

/* user.reg's defaults, added before wineserver loads it: only the values a key lacks (the user may have
 * changed one).
 * - Font names Windows programs ask for, given the package's Liberation 2 fonts (metric-compatible with
 *   Arial, Times New Roman and Courier New; app/package.sh puts them beside Wine's own). DirectWrite and
 *   win32u both read HKCU\Software\Wine\Fonts\Replacements, and leave a name alone when a font has it.
 *   Before, Chromium (Steam's web helper) found none of its last resorts (Arial, Segoe UI, Microsoft Sans
 *   Serif, Times New Roman, Courier New...: Wine's Tahoma is not one of them) and drew no text (v00.55).
 * - Direct3D 8 to 11 from DXVK, on the PS4's GPU through Vulkan (install_dxvk puts its DLLs in the
 *   prefix; Settings > Diagnostics can give programs Wine's own again). Steam's processes keep Wine's:
 *   they only ask what the GPU is, and RADV would open it in each of them.
 * - Sound from wineps4.drv, which is also Wine's audio driver: mmdevapi tries the drivers named in
 *   HKCU\Software\Wine\Drivers, Audio ("pulse,alsa,oss,coreaudio" without it: none of them here, so
 *   v00.60's programs had no audio device at all). */
struct reg_default
{
    const char *key;    /* as in the file: backslashes doubled */
    const char *name;
    const char *value;
};

#define DLL_OVERRIDES "Software\\\\Wine\\\\DllOverrides"
#define STEAM_DLLS    "Software\\\\Wine\\\\AppDefaults\\\\steam.exe\\\\DllOverrides"
#define WEB_DLLS      "Software\\\\Wine\\\\AppDefaults\\\\steamwebhelper.exe\\\\DllOverrides"
#define GTA4_DLLS     "Software\\\\Wine\\\\AppDefaults\\\\GTAIV.exe\\\\DllOverrides"
#define FONT_NAMES    "Software\\\\Wine\\\\Fonts\\\\Replacements"
#define DRIVERS       "Software\\\\Wine\\\\Drivers"

static const struct reg_default user_defaults[] =
{
    { FONT_NAMES, "Arial", "Liberation Sans" },
    { FONT_NAMES, "Helvetica", "Liberation Sans" },
    { FONT_NAMES, "Segoe UI", "Liberation Sans" },
    { FONT_NAMES, "Microsoft Sans Serif", "Liberation Sans" },
    { FONT_NAMES, "Verdana", "Liberation Sans" },
    { FONT_NAMES, "Calibri", "Liberation Sans" },
    { FONT_NAMES, "Times New Roman", "Liberation Serif" },
    { FONT_NAMES, "Georgia", "Liberation Serif" },
    { FONT_NAMES, "Courier New", "Liberation Mono" },
    { FONT_NAMES, "Consolas", "Liberation Mono" },
    { FONT_NAMES, "Lucida Console", "Liberation Mono" },
    { DLL_OVERRIDES, "d3d8", "native,builtin" },
    { DLL_OVERRIDES, "d3d9", "native,builtin" },
    { DLL_OVERRIDES, "d3d10core", "native,builtin" },
    { DLL_OVERRIDES, "d3d11", "native,builtin" },
    { DLL_OVERRIDES, "dxgi", "native,builtin" },
    { STEAM_DLLS, "d3d9", "builtin" },
    { STEAM_DLLS, "d3d11", "builtin" },
    { STEAM_DLLS, "dxgi", "builtin" },
    { WEB_DLLS, "d3d9", "builtin" },
    { WEB_DLLS, "d3d11", "builtin" },
    { WEB_DLLS, "dxgi", "builtin" },
    /* (v01.00) GTA IV's 1911.dll makes a Direct3D 12 device and swapchain: Wine's d3d12 (vkd3d) takes only Wine's
     * own DXGI adapter (IWineDXGIAdapter; DXVK's answered "unknown interface", no device, a crash at once) and
     * DXVK's DXGI makes swapchains only for DXVK's devices. The game's Direct3D 9 stays DXVK's. */
    { GTA4_DLLS, "dxgi", "builtin" },
    { DRIVERS, "Audio", "ps4" },
    /* (v00.76) Wine's XInput only: a game's install script runs DirectX's redistributable (DXSETUP), which can put
     * Microsoft's xinput1_3.dll in system32, and that one talks to a real Xbox controller's driver: the PS4's
     * controllers reach games as HID gamepads through winebus (dlls/winebus.sys/bus_ps4.c), which only Wine's
     * xinput reads */
    { DLL_OVERRIDES, "xinput1_1", "builtin" },
    { DLL_OVERRIDES, "xinput1_2", "builtin" },
    { DLL_OVERRIDES, "xinput1_3", "builtin" },
    { DLL_OVERRIDES, "xinput1_4", "builtin" },
    { DLL_OVERRIDES, "xinput9_1_0", "builtin" },
};

/* the registry file's text with one value added to a key (made if missing), or the same text when the key
 * has the value already; *size follows */
static char *reg_add_value( char *text, size_t *size, const struct reg_default *def )
{
    char header[160], quoted[96], line[160], *key, *end, *body, *found, *out;
    size_t at, len;

    snprintf( header, sizeof(header), "\n[%s]", def->key );
    snprintf( quoted, sizeof(quoted), "\n\"%s\"=", def->name );
    snprintf( line, sizeof(line), "\"%s\"=\"%s\"\n", def->name, def->value );
    if ((key = strstr( text, header )))
    {
        if (!(end = strstr( key + 1, "\n[" ))) end = text + *size;  /* (the key's lines end at the next key) */
        if ((found = strstr( key, quoted )) && found < end) return text;
        body = strchr( key + 1, '\n' );  /* after its line, and its #time= line */
        while (body && body < end && body[1] == '#') body = strchr( body + 1, '\n' );
        at = body && body < end ? (size_t)(body + 1 - text) : (size_t)(end - text);
        len = strlen( line );
        if (!(out = malloc( *size + len + 1 ))) return text;
        memcpy( out, text, at );
        memcpy( out + at, line, len );
        memcpy( out + at + len, text + at, *size - at + 1 );
    }
    else
    {
        char block[400];

        len = snprintf( block, sizeof(block), "%s[%s] %lu\n%s", *size && text[*size - 1] == '\n' ? "\n" : "\n\n",
                        def->key, (unsigned long)time( NULL ), line );
        if (!(out = malloc( *size + len + 1 ))) return text;
        memcpy( out, text, *size );
        memcpy( out + *size, block, len + 1 );
    }
    free( text );
    *size += len;
    return out;
}

/* v00.58 wrote its keys with single backslashes, which Wine's registry reads as top-level keys named
 * "SoftwareWineDllOverrides" and the like (its DXVK overrides never applied): those go. The text's length
 * after, how many went in *dropped. */
static size_t drop_v0058_keys( char *text, size_t len, unsigned int *dropped )
{
    static const char junk[] = "\n[SoftwareWine";
    char *at, *end;

    while ((at = strstr( text, junk )))
    {
        if (!(end = strstr( at + 1, "\n[" ))) end = text + len;
        memmove( at, end, text + len - end + 1 );
        len -= end - at;
        (*dropped)++;
    }
    return len;
}

/* TEMP and TMP as the console's user has them: the package's prefix was made on the PC as another user,
 * whose temporary folder doesn't exist here (C:\users\shiro\AppData\Local\Temp: Fightcade 2's launcher
 * said "cannot create temporary directory", #9); make_user_folders makes this one at every start. The
 * other folders keep the PC user's names (programs' saves are there already). */
static const struct reg_edit user_line_edits[] =
{
    { "Environment", "\"TEMP\"=", "\"TEMP\"=str(2):\"%USERPROFILE%\\\\AppData\\\\Local\\\\Temp\"", "TEMP" },
    { "Environment", "\"TMP\"=", "\"TMP\"=str(2):\"%USERPROFILE%\\\\AppData\\\\Local\\\\Temp\"", "TMP" },
};

/* (v01.00) Windows' service manager waits 60 s, not Wine's 10, for a starting service to answer: Steam's
 * SteamService.exe runs outside the 7 at a low priority and took longer, so services.exe gave up on it ("failed
 * to start") and ended it, and Steam said its service wasn't working. Wine reads it as a string. */
static const struct reg_default system_defaults[] =
{
    { "System\\\\ControlSet001\\\\Control", "ServicesPipeTimeout", "60000" },
};

static void add_system_defaults( void )
{
    char *text;
    size_t len, before;
    unsigned int i, added = 0;
    long size;
    FILE *f = fopen( PREFIX_DIR "/system.reg", "rb" );

    if (!f) return;
    fseek( f, 0, SEEK_END );
    size = ftell( f );
    fseek( f, 0, SEEK_SET );
    if (size <= 0 || !(text = malloc( size + 1 )))
    {
        fclose( f );
        return;
    }
    if (fread( text, 1, size, f ) != (size_t)size) size = 0;
    fclose( f );
    len = size > 0 ? size : 0;
    text[len] = 0;
    for (i = 0; len && i < sizeof(system_defaults) / sizeof(system_defaults[0]); i++)
    {
        before = len;
        text = reg_add_value( text, &len, &system_defaults[i] );
        if (len != before) added++;
    }
    if (added && (f = fopen( PREFIX_DIR "/system.reg.new", "wb" )))
    {
        const int ok = fwrite( text, 1, len, f ) == len;
        if (!fflush( f ) && !fsync( fileno( f )) && !fclose( f ) && ok &&
            !rename( PREFIX_DIR "/system.reg.new", PREFIX_DIR "/system.reg" ))
            logf_( "wineps4: system.reg defaults added: %u (ServicesPipeTimeout)\n", added );
    }
    free( text );
}

static void add_user_defaults( void )
{
    char *text, added[512] = "";
    size_t len, before;
    unsigned int i, dropped = 0;
    long size;
    FILE *f = fopen( PREFIX_DIR "/user.reg", "rb" );

    if (!f) return;
    fseek( f, 0, SEEK_END );
    size = ftell( f );
    fseek( f, 0, SEEK_SET );
    if (size <= 0 || !(text = malloc( size + 1 )))
    {
        fclose( f );
        return;
    }
    if (fread( text, 1, size, f ) != (size_t)size) size = 0;
    fclose( f );
    len = size > 0 ? size : 0;
    text[len] = 0;
    if (len) len = drop_v0058_keys( text, len, &dropped );
    for (i = 0; len && i < sizeof(user_defaults) / sizeof(user_defaults[0]); i++)
    {
        before = len;
        text = reg_add_value( text, &len, &user_defaults[i] );
        if (len != before)
            snprintf( added + strlen( added ), sizeof(added) - strlen( added ), "%s%s", added[0] ? ", " : " ",
                      user_defaults[i].name );
    }
    for (i = 0; len && i < sizeof(user_line_edits) / sizeof(user_line_edits[0]); i++)
        if (apply_reg_line( &text, &len, &user_line_edits[i] ))
            snprintf( added + strlen( added ), sizeof(added) - strlen( added ), "%s%s", added[0] ? ", " : " ",
                      user_line_edits[i].name );
    if ((added[0] || dropped) && (f = fopen( PREFIX_DIR "/user.reg.new", "wb" )))
    {
        const int ok = fwrite( text, 1, len, f ) == len;
        if (!fclose( f ) && ok && !rename( PREFIX_DIR "/user.reg.new", PREFIX_DIR "/user.reg" ))
        {
            if (dropped) logf_( "wineps4: user.reg: %u keys v00.58 wrote misnamed removed\n", dropped );
            if (added[0]) logf_( "wineps4: user.reg defaults added:%s\n", added );
        }
    }
    free( text );
}

/* (v01.22) Wine Mono's support package: what its MSI puts in a prefix, the keys installers, launchers and Steam's
 * redistributable checks look for ("NET Framework Setup\NDP\v4\Full", XNA 4.0's, mscoree's classes) and the
 * Framework folders with machine.config and fake DLLs. Wine Mono itself and wine-gecko are shared, in the package
 * (share/wine/mono, share/wine/gecko: Wine finds them through WINEDATADIR), and the prefix never runs an installer:
 * this part was made on the PC by running the MSI once on a copy of the prefix (scripts/fetch-addons.sh). Its keys
 * are appended to system.reg before wineserver loads it (wineserver merges a key named twice: server/registry.c
 * load_key) and its files copied, whenever system.reg lacks its first key, which names the Mono version: a new
 * prefix, a registry put back from the package, a newer Mono.
 * (v01.24) The same for winegstreamer's registration (app/media/system.reg, scripts/make-media-reg.sh: its
 * classes and its DirectShow splitter, which games' videos go through), which has no files. */
#define MONO_SUPPORT_DIR WINE_APP_DIR "/mono-support"
#define MEDIA_KEYS_DIR WINE_APP_DIR "/media"

static void add_registry_keys( const char *dir, const char *status, const char *what )
{
    char path[256], *delta, *text, *keys, *end, mark[160];
    struct stat st;
    FILE *f;
    int ok;

    snprintf( path, sizeof(path), "%s/system.reg", dir );
    if (!(delta = read_whole( path ))) return;  /* (a package without it) */
    if (!(keys = strstr( delta, "\n[" )) || !(end = strchr( keys, ']' )) || end - keys >= (long)sizeof(mark))
    {
        logf_( "wineps4: %s has no keys\n", path );
        free( delta );
        return;
    }
    memcpy( mark, keys, end + 1 - keys );  /* "\n[Software\\Wine\\WinePS4\\MonoSupport\\<version>]" */
    mark[end + 1 - keys] = 0;
    if (!(text = read_whole( PREFIX_DIR "/system.reg" )) || strstr( text, mark ))
    {
        free( text );
        free( delta );
        return;
    }
    ps4_shell_status( status );
    snprintf( path, sizeof(path), "%s/drive_c", dir );
    ok = stat( path, &st ) ? 1 : copy_tree( path, PREFIX_DIR "/drive_c" );
    if ((f = fopen( PREFIX_DIR "/system.reg.new", "wb" )))
    {
        const size_t len = strlen( text + 1 );
        ok &= fwrite( text + 1, 1, len, f ) == len;
        if (len && text[len] != '\n') ok &= fputc( '\n', f ) != EOF;
        ok &= fprintf( f, "%s", keys ) >= 0;
        if (!fflush( f ) && !fsync( fileno( f )) && !fclose( f ) && ok &&
            !rename( PREFIX_DIR "/system.reg.new", PREFIX_DIR "/system.reg" ))
            logf_( "wineps4: %s added to the prefix (%s)\n", what, mark + 1 );
        else
            logf_( "wineps4: %s could not be added: %s\n", what, strerror( errno ));
    }
    else logf_( "wineps4: %s: no system.reg.new: %s\n", what, strerror( errno ));
    free( text );
    free( delta );
}

/* Whether two DLLs start with the same 1 KB: the linker writes a checksum and the build's time there, so two builds
 * of the same size (their sections are padded to 4 KB) are told apart without reading them whole. */
static int same_dll_header( const char *a, const char *b )
{
    char x[1024], y[1024];
    FILE *f = fopen( a, "rb" ), *g = fopen( b, "rb" );
    const int same = f && g && fread( x, 1, sizeof(x), f ) == sizeof(x) && fread( y, 1, sizeof(y), g ) == sizeof(y) &&
                     !memcmp( x, y, sizeof(x) );

    if (f) fclose( f );
    if (g) fclose( g );
    return same;
}

/* DXVK (Direct3D 8 to 11 on Vulkan), from the package (app/package.sh) into the prefix: its 64-bit DLLs
 * in system32, its 32-bit ones in syswow64, where Wine's own were; each when it isn't the same file
 * already (a new package's DXVK, or Wine's DLL a prefix copy put back). user.reg's DLL overrides make
 * Wine take them (add_user_defaults). */
static void install_dxvk( void )
{
    static const char *const dlls[] = { "d3d8.dll", "d3d9.dll", "d3d10core.dll", "d3d11.dll", "dxgi.dll" };
    static const char *const sides[][2] = { { "x64", "system32" }, { "x32", "syswow64" } };
    unsigned int i, j, copied = 0, failed = 0;
    char from[256], to[256];
    struct stat a, b;

    for (i = 0; i < 2; i++)
        for (j = 0; j < sizeof(dlls) / sizeof(dlls[0]); j++)
        {
            snprintf( from, sizeof(from), WINE_APP_DIR "/dxvk/%s/%s", sides[i][0], dlls[j] );
            snprintf( to, sizeof(to), PREFIX_DIR "/drive_c/windows/%s/%s", sides[i][1], dlls[j] );
            if (stat( from, &a )) continue;
            if (!stat( to, &b ) && b.st_size == a.st_size && same_dll_header( from, to )) continue;
            if (copy_file( from, to, 0644 )) copied++;
            else failed++;
        }
    if (copied || failed) logf_( "wineps4: DXVK's DLLs into the prefix: %u copied, %u failed\n", copied, failed );
}

/* Wine's startup, once per app start: wineboot --init (this machine's registry keys, then
 * services.exe, which stays), and beside it the Windows desktop, explorer.exe /desktop, which stays
 * too (the wineserver no longer closes the desktop when its last program ends: server/winstation.c).
 * A program's first window waited for explorer.exe otherwise, and for the rpcss.exe it starts, every
 * time the last program had ended; the first one also for the font cache it makes (FreeType reads
 * every font). The programs wait for both (ps4_wine_ready): explorer.exe until its display driver
 * reaches the desktop (the desktop window is made), it ends, or 20 s passed. */
static void boot_windows( void )
{
    static char *const boot_args[] = { (char *)"C:\\windows\\system32\\wineboot.exe", (char *)"--init", NULL };
    static char *const desktop_args[] = { (char *)"C:\\windows\\system32\\explorer.exe", (char *)"/desktop", NULL };
    static char *const boot_env[] = { (char *)"WINEPS4_BOOT=1", NULL };
    const double start = app_seconds();
    int pid;

    disable_prefix_update();
    boot_pid = launch( boot_args, boot_env, NULL );
    if (boot_pid == -1) logf_( "wineps4: wineboot did not start: %s\n", strerror( errno ) );
    explorer_pid = pid = launch( desktop_args, NULL, NULL );
    if (pid == -1) logf_( "wineps4: explorer.exe did not start: %s\n", strerror( errno ) );
    while (!wine_booted && boot_pid != -1)
    {
        if (app_seconds() - start > 120)
        {
            logf_( "wineps4: wineboot still running after 120 s: ended; programs start anyway\n" );
            ps4_local_kill( boot_pid );
            break;
        }
        usleep( 20000 );
    }
    if (wine_booted) logf_( "wineps4: wineboot done in %.1f s\n", app_seconds() - start );
    wine_booted = 1;
    while (pid != -1 && explorer_pid == pid && !ps4_shell_display_connected( pid ) && app_seconds() - start < 20)
        usleep( 20000 );
    if (pid != -1)
    {
        if (explorer_pid != pid) logf_( "wineps4: explorer.exe ended before it made the desktop\n" );
        else if (!ps4_shell_display_connected( pid )) logf_( "wineps4: no Windows desktop after 20 s: programs start anyway\n" );
        else logf_( "wineps4: Windows desktop up in %.1f s\n", app_seconds() - start );
    }
    desktop_up = 1;
}

/* The Windows user's folders (C:\users\ps4): the prefix comes from the PC, where its user had
 * another name, so the console's had only what Wine makes on demand (AppData): no Downloads for
 * browsers to save to, no Desktop or Documents, no AppData\LocalLow (v00.46: cryptnet's revocation
 * cache failed in Steam) */
static void make_user_folders( void )
{
    static const char *const folders[] = {
        "AppData", "AppData/Local", "AppData/Local/Temp", "AppData/LocalLow", "AppData/Roaming",
        "Contacts", "Desktop", "Documents", "Downloads", "Favorites", "Links", "Music", "Pictures",
        "Saved Games", "Searches", "Videos",
    };
    /* (v01.57) every user's: a game can ask for them without having them made (CSIDL_COMMON_DOCUMENTS) */
    static const char *const shared[] = { "", "/Desktop", "/Documents", "/Downloads", "/Music", "/Pictures", "/Videos" };
    const char *user = getenv( "USER" );
    char path[512];
    unsigned int i, made = 0, failed = 0;

    /* (v01.37) the package's prefix has no users folder at all: on a first install every mkdir below failed,
     * Wine later made only AppData, and Ultimate Spider-Man (SHGetFolderPath(CSIDL_PERSONAL) without
     * CSIDL_FLAG_CREATE) got no Documents, fopen'd its saves under no folder and crashed in fseek(NULL) */
    mkdir( PREFIX_DIR "/drive_c/users", 0777 );
    snprintf( path, sizeof(path), PREFIX_DIR "/drive_c/users/%s", user ? user : "ps4" );
    mkdir( path, 0777 );
    for (i = 0; i < sizeof(folders) / sizeof(folders[0]); i++)
    {
        snprintf( path, sizeof(path), PREFIX_DIR "/drive_c/users/%s/%s", user ? user : "ps4", folders[i] );
        if (!mkdir( path, 0777 )) made++;
        else if (errno != EEXIST) failed++;
    }
    for (i = 0; i < sizeof(shared) / sizeof(shared[0]); i++)
    {
        snprintf( path, sizeof(path), PREFIX_DIR "/drive_c/users/Public%s", shared[i] );
        if (!mkdir( path, 0777 )) made++;
        else if (errno != EEXIST) failed++;
    }
    if (made || failed)
        logf_( "wineps4: the user's folders (Documents, Desktop...): %u made, %u could not be made\n", made, failed );
}

/* Settings > Diagnostics > Freeze report (WINEPS4_FREEZE_REPORT=0: off). v00.61 froze 100 s into
 * Steam with nothing in wine.log to say where. The desktop's loop and the thread that writes the log
 * each move a count; when one stands still for 6 s (the log thread with output waiting in its pipe),
 * where each of the desktop's threads is goes into hang.log (wineserver's thread among them), and
 * wine.log says so, written straight: the pipe may be what stands. Once a stand, three at most.
 * Nothing here takes a lock or prints with printf (ps4-kit's stdio lock: v00.63's report stopped
 * part way). (wineserver alone may rightly wait long, with only Windows' own programs: its stand is
 * told where it matters, when it stops taking the desktop's input, server/ps4_input.inc.) */
#define FREEZE_SECONDS 6
#define PS4_FIONREAD 0x4004667fUL  /* FreeBSD's (the C library's headers have Linux's) */
extern unsigned int ps4_request_seq;  /* wineserver's requests so far (server/fd.c) */
extern void ps4_dump_threads_quiet( const char *reason );
extern volatile int ps4_windows_lock_holder;  /* (port/ps4_wine_port.c, set by shell/winwindows.cpp) */
extern volatile int ps4_server_where, ps4_server_req, ps4_server_req_pid;  /* (server/fd.c) */
extern const char *ps4_request_name( int req );  /* (server/trace.c) */
int sceKernelAvailableFlexibleMemorySize( size_t *size );

/* where wineserver's thread is now: told by the server itself, as its thread may not answer the
 * dump's signal (v00.63's dump got no further than the thread before it) */
static void server_where( struct ps4_line *text )
{
    const int where = ps4_server_where;

    if (where == 1)
    {
        ps4_line_str( text, " (now in its request " );
        ps4_line_str( text, ps4_request_name( ps4_server_req ) );
        ps4_line_str( text, " from process " );
        ps4_line_num( text, ps4_server_req_pid );
        ps4_line_str( text, ")" );
    }
    else ps4_line_str( text, where == 0 ? " (now waiting for its programs)" : where == 2 ? " (now on a file's event)"
                                                                                    : " (now running its timers)" );
}

/* a line into wine.log with its time, built and written without printf or a lock */
static void freeze_log( struct ps4_line *line )
{
    struct ps4_line out;

    out.len = 0;
    ps4_line_str( &out, "[" );
    ps4_line_seconds( &out, app_seconds(), 4 );
    ps4_line_str( &out, "] " );
    line->text[line->len] = 0;
    ps4_line_str( &out, line->text );
    ps4_line_str( &out, "\n" );
    if (log_fd >= 0) write( log_fd, out.text, out.len );
    __atomic_add_fetch( &log_writes, 1, __ATOMIC_RELAXED );
}

/* the kernel report's lines for wine.log (port/ps4_kstate.c) */
static void kstate_log( const char *line )
{
    struct ps4_line l;

    l.len = 0;
    ps4_line_str( &l, line );
    freeze_log( &l );
}

/* The kernel's view of the app's threads at a freeze (port/ps4_kstate.c), on a thread of its own: it
 * and the signals' dump don't wait for each other (v00.64's dump stood part way, and nothing after
 * it was told). */
static int kstate_wake[2] = { -1, -1 };
static char kstate_reason[256];

static void *kstate_thread( void *arg )
{
    sigset_t set;
    char c;

    sigfillset( &set );
    pthread_sigmask( SIG_BLOCK, &set, NULL );
    ps4_kit_set_thread_priority( PS4_PRIO_REPORT );  /* (before ps4_kstate_probe: it reads its own record) */
    ps4_thread_name( "kernel report" );
    ps4_touch_stack( 64 << 10 );
    ps4_kstate_prepare();  /* (its pages touched now: the freeze may be the memory's) */
    ps4_kstate_probe();
    ps4_thread_profile_start();  /* (v00.86: Settings > Diagnostics > Thread profile; its records' layout known now) */
    while (early_syscall3( 3 /* SYS_read */, kstate_wake[0], (long)&c, 1 ) == 1) ps4_wine_kstate_report( kstate_reason );
    return NULL;
}

static void *freeze_watch( void *arg )
{
    unsigned int desktop = desktop_beats, output = output_beats, requests[FREEZE_SECONDS] = { 0 };
    int desktop_still = 0, output_still = 0, reports = 0, standing = 0, tick = 0;
    struct ps4_line text;
    size_t flexible = 0;
    pthread_t thread;
    sigset_t set;

    sigfillset( &set );
    pthread_sigmask( SIG_BLOCK, &set, NULL );
    ps4_kit_set_thread_priority( PS4_PRIO_REPORT );
    ps4_thread_name( "freeze watch" );
    ps4_touch_stack( 64 << 10 );  /* (its report's pages: v00.66's was never written) */
    if (!pipe( kstate_wake ) && !pthread_create( &thread, NULL, kstate_thread, NULL )) pthread_detach( thread );
    for (;;)
    {
        int pending = 0;

        sleep( 1 );
        if (!desktop_beats) continue;  /* (the desktop's loop has not started yet: its screen, its wallpaper) */
        if (output_read_fd >= 0 && ioctl( output_read_fd, PS4_FIONREAD, &pending )) pending = 0;
        desktop_still = desktop_beats == desktop ? desktop_still + 1 : 0;
        output_still = output_beats == output && pending > 0 ? output_still + 1 : 0;
        desktop = desktop_beats;
        output = output_beats;
        requests[tick++ % FREEZE_SECONDS] = ps4_request_seq;  /* (the one 10 s ago is overwritten next) */
        if (desktop_still < FREEZE_SECONDS && output_still < FREEZE_SECONDS)
        {
            standing = 0;
            continue;
        }
        if (standing || reports == 3) continue;
        standing = 1;
        reports++;
        text.len = 0;
        ps4_line_str( &text, "wineps4: a freeze: the desktop's loop still for " );
        ps4_line_num( &text, desktop_still );
        ps4_line_str( &text, " s, the log thread for " );
        ps4_line_num( &text, output_still );
        ps4_line_str( &text, output_state == 1 ? " s (writing wine.log, " : output_state == 2 ? " s (giving the desktop its text, "
                                                                                      : " s (reading, " );
        ps4_line_num( &text, pending );
        ps4_line_str( &text, " bytes waiting for it), wineserver " );
        ps4_line_num( &text, ps4_request_seq - requests[tick % FREEZE_SECONDS] );
        ps4_line_str( &text, " requests in the last " );
        ps4_line_num( &text, FREEZE_SECONDS - 1 );
        ps4_line_str( &text, " s" );
        server_where( &text );
        ps4_line_str( &text, ", the desktop's heap " );
        ps4_line_num( &text, (long long)ps4_heap_in_use_mib( NULL ) );  /* (lock-free) */
        ps4_line_str( &text, " MiB in use; the windows' lock " );
        if (ps4_windows_lock_holder)
        {
            ps4_line_str( &text, "held by thread " );
            ps4_line_num( &text, ps4_windows_lock_holder );
        }
        else ps4_line_str( &text, "free" );
        ps4_calls_report( &text );
        ps4_line_str( &text, " (WinePS4 v" WINEPS4_VERSION "): its threads go into /data/WinePS4/hang.log" );
        freeze_log( &text );
        text.text[text.len] = 0;
        /* the kernel's view first (its own thread), then the signals' */
        if (kstate_wake[1] >= 0)
        {
            struct ps4_line reason;

            reason.len = 0;
            ps4_line_str( &reason, "wineps4: a freeze: the desktop's loop still for " );
            ps4_line_num( &reason, desktop_still );
            ps4_line_str( &reason, " s" );
            reason.text[reason.len] = 0;
            memcpy( kstate_reason, reason.text, reason.len + 1 );
            early_syscall3( 4 /* SYS_write */, kstate_wake[1], (long)"", 1 );
        }
        ps4_dump_threads_quiet( text.text );
        /* the app's memory after the report, as asking the kernel may itself be what stands; not its
         * direct memory: v00.69's freeze watch stood in that query here, its line never written (the
         * memory probe asks it on a thread of its own: port/ps4_kstate.c) */
        text.len = 0;
        ps4_line_str( &text, "wineps4: the freeze's thread stacks are in hang.log; the app's flexible memory " );
        ps4_line_num( &text, sceKernelAvailableFlexibleMemorySize( &flexible ) ? -1 : (long long)(flexible >> 20) );
        ps4_line_str( &text, " MiB free" );
        if (ps4_outside_pool() != ~0ull)
        {
            ps4_line_str( &text, ", the pool outside the 7 " );
            ps4_line_num( &text, (long long)(ps4_outside_pool() >> 20) );
            ps4_line_str( &text, " MiB" );
        }
        freeze_log( &text );
    }
    return NULL;
}

static void start_freeze_watch( void )
{
    const char *setting = getenv( "WINEPS4_FREEZE_REPORT" );
    pthread_t thread;

    if (setting && !strcmp( setting, "0" )) return;
    if (!pthread_create( &thread, NULL, freeze_watch, NULL )) pthread_detach( thread );
}

/* the programs' ends, for the desktop */
static void *reaper_thread( void *arg )
{
    ps4_thread_register();  /* (the freeze report's) */
    ps4_thread_name( "reaper" );
    for (;;)
    {
        int status = 0;
        const pid_t pid = waitpid( -1, &status, 0 );
        if (pid > 0 && ps4_outside_child( pid )) continue;  /* (its socket told its end, with the whole exit code) */
        if (pid > 0)
        {
            const int code = WIFEXITED( status ) ? WEXITSTATUS( status ) : 128 + WTERMSIG( status );
            logf_( "wineps4: process %d ended (%s %d)\n", (int)pid, WIFEXITED( status ) ? "exit code" : "signal",
                   WIFEXITED( status ) ? code : WTERMSIG( status ) );
            process_gone( pid, code );
        }
        else sleep( 1 );  /* none running */
    }
    return NULL;
}

/* the program's arguments from launch.txt (removed: it runs once) or run.txt, into args; false: none */
static int read_program( const char *path, int remove_it, char **args, int max )
{
    char line[1024];
    int n = 0;
    FILE *f = fopen( path, "r" );

    if (!f) return 0;
    while (n < max - 1 && fgets( line, sizeof(line), f ))
    {
        char *end = line + strlen( line );
        while (end > line && (end[-1] == '\n' || end[-1] == '\r')) *--end = 0;
        if (line[0] && line[0] != '#') args[n++] = strdup( line );
    }
    fclose( f );
    if (remove_it) unlink( path );
    args[n] = NULL;
    return n > 0;
}

extern void ps4_files_watch( void );
extern void ps4_budget_log( const char *why );
extern void ps4_release_gpu_space( void );

/* the console's open files, every 5 s (port/ps4_wine_dirs.c; Settings > Diagnostics > Open files) */
static void *files_thread( void *arg )
{
    ps4_thread_register();
    ps4_thread_name( "files" );
    for (;;)
    {
        ps4_files_watch();
        sleep( 5 );
    }
    return NULL;
}

/* the desktop's Windows: the prefix (copied on a version's first start), wineserver, Windows' own
 * startup; then what launch.txt or run.txt asks for */
static void *setup_thread( void *arg )
{
    static char *args[64];
    pthread_t reaper, files;
    const char *files_log = getenv( "WINEPS4_FILES_LOG" );
    int waited;

    ps4_shell_status( "starting" );
    if (!setup_prefix()) return NULL;
    check_registry();
    make_user_folders();
    trim_windows_startup();
    add_user_defaults();
    add_system_defaults();
    add_registry_keys( MONO_SUPPORT_DIR, "adding .NET's registry keys and folders (once)", "Wine Mono's support package" );
    add_registry_keys( MEDIA_KEYS_DIR, "adding the video decoders' registry keys (once)", "the video decoders' classes" );
    install_dxvk();
    ps4_start_wineserver_listening();
    /* (its socket is there once the thread has opened it, before the registry loads: the first
     * program queues; a server that can't start ends at once) */
    for (waited = 0; waited < 20 && !__atomic_load_n( &ps4_wineserver_stopped, __ATOMIC_SEQ_CST ); waited++)
        usleep( 5000 );
    if (__atomic_load_n( &ps4_wineserver_stopped, __ATOMIC_SEQ_CST ))
    {
        ps4_shell_status( "did not start: wineserver stopped (see /data/WinePS4/wine.log)" );
        logf_( "wineps4: wineserver did not start\n" );
        return NULL;
    }
    if (!ps4_spawn_broker_start()) logf_( "wineps4: programs start their processes themselves\n" );
    {
        /* (raised to its most by wineserver as it started: every program's handles are open here
         * too; FreeBSD's number, the C library's headers have Linux's) */
        struct rlimit files;
        if (!getrlimit( 8 /* RLIMIT_NOFILE */, &files ))
            logf_( "wineps4: open files: %llu at once (the most allowed %llu)\n", (unsigned long long)files.rlim_cur,
                   (unsigned long long)files.rlim_max );
    }
    /* the PS4's budget for the app (its open files are the ones that ran out; Settings > Diagnostics >
     * Budget log); then the app's GPU address space, which the PS4 gave the desktop, freed for the
     * programs' Vulkan before any starts (port/ps4_wine_port.c; v00.70 without it: no GPU for games) */
    if (!files_log || strcmp( files_log, "0" )) ps4_budget_log( "the app's, at start" );
    ps4_release_gpu_space();
    wine_ready = 1;
    if (!pthread_create( &reaper, NULL, reaper_thread, NULL )) pthread_detach( reaper );
    if ((!files_log || strcmp( files_log, "0" )) && !pthread_create( &files, NULL, files_thread, NULL ))
        pthread_detach( files );
    boot_windows();
    ps4_shell_status( NULL );
    logf_( "wineps4: Windows is ready, %.1f s after the app started\n", app_seconds() );
    if (read_program( WINEPS4_LAUNCH_FILE, 1, args, 64 ) || read_program( DATA_DIR "/run.txt", 0, args, 64 ))
        ps4_shell_launch( args );
    return NULL;
}

/* A program process: Wine, on the main thread, for the program in argv[1] */
/* (v01.58) A copy of all the shaders a program uses in one file, in the order it asks for them, read at its start (Mesa's
 * util/disk_cache_pack.h): the cache is a file for each, and 500 of them took the disk 3.9 s in the middle of a level's
 * load (Granny Remake). WINEPS4_SHADER_PACK=0: off */
static void shader_pack( const char *image )
{
    const char *on = getenv( "WINEPS4_SHADER_PACK" ), *name, *p;
    char path[512];
    size_t n;

    unsetenv( "MESA_SHADER_PACK" );  /* (the parent program's) */
    if ((on && !strcmp( on, "0" )) || !image) return;
    for (name = p = image; *p; p++) if (*p == '/' || *p == '\\') name = p + 1;
    if (!*name) return;
    mkdir( DATA_DIR "/shadercache/packs", 0777 );
    n = snprintf( path, sizeof(path), DATA_DIR "/shadercache/packs/" );
    for (; *name && n < sizeof(path) - 6; name++) path[n++] = *name >= 'A' && *name <= 'Z' ? *name + 32 : *name;
    strcpy( path + n, ".pack" );
    setenv( "MESA_SHADER_PACK", path, 1 );
}

/* A program's GPU (Vulkan on RADV, Direct3D on DXVK): RADV keeps the shaders it compiles in the data
 * folder (DXVK's games compile thousands; a cache makes the next start quick), and Settings > Apps can
 * give programs Wine's own Direct3D again (WINEPS4_DXVK=0; the registry's overrides are DXVK's,
 * add_user_defaults) */
static void gpu_environment( const char *image )
{
    const char *dxvk = getenv( "WINEPS4_DXVK" );

    const char *gl_log = getenv( "WINEPS4_VULKAN_LOG" );

    mkdir( DATA_DIR "/shadercache", 0777 );
    setenv( "MESA_SHADER_CACHE_DIR", DATA_DIR "/shadercache", 0 );
    shader_pack( image );
    if (dxvk && !strcmp( dxvk, "0" ))
    {
        /* (v01.23: added to the desktop's WINEDLLOVERRIDES, winemenubuilder.exe=d; until then it was
         * never set, the desktop's value being there already) */
        const char *now = getenv( "WINEDLLOVERRIDES" );
        char value[512];

        snprintf( value, sizeof(value), "%s%sd3d8,d3d9,d3d10core,d3d11,dxgi=b", now && *now ? now : "", now && *now ? ";" : "" );
        setenv( "WINEDLLOVERRIDES", value, 1 );
    }
    /* OpenGL (v00.74, wineps4.drv's opengl.c): Mesa's surfaceless EGL on Zink, which runs on RADV without a DRM
     * device through Kopper (OrbisWeb's Mesa patch); EGL says how its start went (Settings > Diagnostics >
     * Vulkan log: debug lines, else warnings) and Zink when its guards catch a freed buffer */
    setenv( "MESA_LOADER_DRIVER_OVERRIDE", "zink", 0 );
    setenv( "EGL_LOG_LEVEL", gl_log && !strcmp( gl_log, "0" ) ? "warning" : "info", 0 );
    setenv( "WISP_ZINK_LOG", gl_log && !strcmp( gl_log, "0" ) ? "0" : "1", 0 );
}

/* Chromium's browsers (Steam's web helper among them) are told of the app's free memory less 1 GiB
 * (ps4_wine_vm.c's ps4_vm_set_memory_margin) */
extern void ps4_vm_set_memory_margin( unsigned long long margin );

static void chromium_memory_margin( const char *image )
{
    static const char *const browsers[] = { "chrome.exe", "msedge.exe", "brave.exe", "vivaldi.exe", "opera.exe",
                                            "steamwebhelper.exe", "msedgewebview2.exe" };
    const char *name = image, *p;
    unsigned int i;

    for (p = image; *p; p++)
        if (*p == '\\' || *p == '/') name = p + 1;
    for (i = 0; i < sizeof(browsers) / sizeof(browsers[0]); i++)
        if (!strcasecmp( name, browsers[i] ))
        {
            ps4_vm_set_memory_margin( 1ull << 30 );
            /* (v01.36) and told the machine has 636 MiB, as before: Chromium sizes its JavaScript heaps and caches
             * by it (a quarter of it each), and Steam's web helper was held to the memory guard already (v01.25) */
            setenv( "WINEPS4_REAL_RAM", "0", 1 );
            return;
        }
}

/* ps4-kit's starvation guard in the desktop, over its own threads (v00.72): a thread that stood ready
 * with no core for a second runs at PS4_PRIO_GUARD_BOOST for a quarter of one.
 * The PS4 has neither Windows' time slices nor its starvation boost: v00.70 froze with the desktop's
 * loop, wineserver and the mixer ready and given no core for 44 s; GoW Ascension's threads waited 70 s
 * behind the system on the core it shares with the app. Its lines in wine.log ("[guard]");
 * WINEPS4_GUARD=0 (Settings > Diagnostics): off. */
static void start_guard( void )
{
    const char *guard = getenv( "WINEPS4_GUARD" );

    if (guard && !strcmp( guard, "0" )) return;
    ps4_kit_start_starvation_guard( 250, 1000, PS4_PRIO_GUARD_BOOST, 2 );
}

/* (v01.54) A guard in the program itself, over its own threads. The desktop's looked at the programs' too,
 * but the kernel's rtprio_thread finds only threads of the caller's own process: it never raised one. The
 * PS4 gives the cores to the highest priorities alone, so a program with seven busy threads at normal
 * priority or above left its lower ones (DXVK's shader compilers, at Windows' lowest) no time for as long
 * as they were busy. (v01.53's run of Granny Remake: nine threads ready with no core as the picture stopped,
 * then 110 s with no frame and 95% of the cores in use; that the busy ones waited for those nine is inferred.)
 * Windows gives such threads a turn every few seconds.
 * Here one that got under 5% of a core for a quarter second shares the cores with the normal ones until it
 * has slept (0.6 s at most, then again: 2 s before v01.65, long enough for shader compilers to take a core from the
 * game's own threads for whole seconds), and has a quarter second above them all if that wasn't enough.
 *
 * Not in Windows' background programs (wineps4-lite.bin, those outside the 7: no memory of the app's, no
 * busy threads) nor launchers' web helpers, which run below the games on purpose. WINEPS4_GUARD=0: off. */
static void program_guard( const char *image )
{
#ifndef WINEPS4_LITE
    const char *guard = getenv( "WINEPS4_GUARD" ), *name = image, *p;
    ps4_guard_options_t options =
    {
        .period_ms = 250, .busy_ms = 100, .starve_ms = 250, .low_share = 5,
        .step = { PS4_PRIO_PROGRAM, PS4_PRIO_GUARD_TOP }, .hold_ms = 600, .turn_ms = 250, .log_fd = 2,
    };

    if (guard && !strcmp( guard, "0" )) return;
    if (ps4_outside_process || ps4_is_web_helper( image )) return;
    for (p = image; *p; p++)
        if (*p == '\\' || *p == '/') name = p + 1;
    snprintf( options.label, sizeof(options.label), "%s", name );
    if (ps4_kit_start_guard( &options ))
        logf_( "wineps4: process %d: no starvation guard\n", (int)getpid() );
#endif
}

/* A program's threads below the desktop's, a launcher's web helper below the games (include/
 * ps4_prio.h); set as the process starts, before Wine starts threads (a process the desktop forked would
 * have kept the priority of the desktop's thread that started it) */
extern void ps4_program_cores( void );  /* (port/ps4_wine_port.c, v01.16) */

/* (v01.65) The settings of its own this process puts in its environment, or takes out of it. A program the desktop starts
 * gets its Windows environment from this one; one that Steam or a launcher starts gets its parent's, and all of these
 * (the frame cap and DXVK's other options, the Windows version, the heap options, GTA IV's video memory, the DLL files)
 * were in wine.log and nowhere else. ntdll puts them in the Windows environment too (dlls/ntdll/unix/env.c,
 * init_startup_info). WINEPS4_CHILD_ENV=0: as before. */
static const char *own_names[128] = { "WINEPS4_DINPUT_POLL" };  /* (the last NULL; this one: a live switch of the desktop's that a
    Windows DLL reads. Not DXVK_HUD: a game keeps the one its launcher's settings gave it; its own go in through own_env) */

const char *const *ps4_program_env_names( void )
{
    static const char *const none[] = { NULL };
    const char *on = getenv( "WINEPS4_CHILD_ENV" );

    return on && !strcmp( on, "0" ) ? none : own_names;
}

static void own_env( const char *name, const char *value )  /* value NULL: taken out */
{
    /* (Wine keeps these two worlds apart: the console's folders are not Windows') */
    static const char *const unix_only[] = { "PATH", "PWD", "HOME", "TEMP", "TMP", "TMPDIR", "WINEPREFIX", "WINEDLLOVERRIDES" };
    unsigned int i;

    if (value) setenv( name, value, 1 );
    else unsetenv( name );
    for (i = 0; i < sizeof(unix_only) / sizeof(unix_only[0]); i++) if (!strcmp( name, unix_only[i] )) return;
    if (!strncmp( name, "XDG_", 4 ) || !strncmp( name, "QT_", 3 )) return;
    for (i = 0; own_names[i]; i++) if (!strcmp( name, own_names[i] )) return;
    if (i < sizeof(own_names) / sizeof(own_names[0]) - 1) own_names[i] = strdup( name );
}

/* (v01.20) Old OpenGL games copy the driver's extension string into a fixed buffer and crash on a
 * long one (id Tech 2/3 games: Quake III, Return to Castle Wolfenstein, the Jedi Knight games, Call of
 * Duty, Soldier of Fortune II, Medal of Honor, Elite Force, Alice): Mesa lists only the extensions up
 * to 2001 for them (MESA_EXTENSION_MAX_YEAR, as playden-ps5 sets it). A value already set stays. */
static void program_env( const char *image )
{
    static const char *const gl_2001[] = { "quake3.exe", "wolfsp.exe", "wolfmp.exe", "et.exe", "jk2sp.exe",
        "jk2mp.exe", "jasp.exe", "jamp.exe", "sof2.exe", "sof2mp.exe", "codsp.exe", "codmp.exe", "coduosp.exe",
        "coduomp.exe", "stvoy.exe", "stvoyhm.exe", "mohaa.exe", "moh_spearhead.exe", "moh_breakthrough.exe",
        "alice.exe", "fakk2.exe", "quake2.exe", "sin.exe", "kingpin.exe", "hexen2.exe", "glquake.exe" };
    const char *slash = image ? strrchr( image, 0x5c /* backslash */ ) : NULL, *name;
    unsigned int i;

    if (!image) return;
    name = slash ? slash + 1 : ((slash = strrchr( image, '/' )) ? slash + 1 : image);
    for (i = 0; i < sizeof(gl_2001) / sizeof(gl_2001[0]); i++)
        if (!strcasecmp( name, gl_2001[i] ))
        {
            if (!getenv( "MESA_EXTENSION_MAX_YEAR" )) setenv( "MESA_EXTENSION_MAX_YEAR", "2001", 1 );
            logf_( "wineps4: %s: OpenGL extensions up to 2001 (an old game's fixed buffer)\n", name );
            break;
        }
    /* (v01.34) GTA IV's video memory read 512 MB. Its check (GTAIV.exe 1.2: 0xDAF4F0/0xDAF7B0, after AMD's ADL,
     * missing here) asks DXGI: over 200 MB dedicated video memory, it takes the adapter's DedicatedSystemMemory,
     * which Wine's dxgi always gives as 0 (dlls/dxgi/adapter.c, "FIXME"), and anything under 200 MB becomes
     * 512 MB. Told 128 MB (wined3d's VideoMemorySize, as DXVK's own GTA IV rule dxgi.maxDeviceMemory = 128), it
     * takes SharedSystemMemory: half the memory Windows' programs are told the machine has (wined3d's OpenGL
     * adapter). That was sysconf's 636 MiB (v01.34 showed 318 MB): GTA IV's process is told 4096 MiB
     * (WINEPS4_PHYS_MB, ntdll's virtual_get_system_info; v01.35), so 2048 MB, the PS4 GPU's own heap (RADV's
     * device-local 2048 MiB), not more for a 32-bit game. Only what Wine's DXGI and GlobalMemoryStatusEx say in
     * its process: its Direct3D 9 stays DXVK's. A game's -availablevidmem (commandline.txt) goes over both; the
     * game page's environment can set either. Settings > Diagnostics > GTA IV video memory off
     * (WINEPS4_GTA4_VRAM=0): as before, 512 MB. */
    if ((!strcasecmp( name, "GTAIV.exe" ) || !strcasecmp( name, "EFLC.exe" )) &&
        !(getenv( "WINEPS4_GTA4_VRAM" ) && !strcmp( getenv( "WINEPS4_GTA4_VRAM" ), "0" )))
    {
        const char *now = getenv( "WINE_D3D_CONFIG" );
        char value[512];

        if (!now || !strstr( now, "VideoMemorySize=" ))
        {
            snprintf( value, sizeof(value), "%s%sVideoMemorySize=128", now && *now ? now : "", now && *now ? "," : "" );
            own_env( "WINE_D3D_CONFIG", value );
        }
        if (!getenv( "WINEPS4_PHYS_MB" )) own_env( "WINEPS4_PHYS_MB", "4096" );
        logf_( "wineps4: %s: DXGI's video memory 128 MB, so the game reads the shared memory, half of the %s MiB it "
               "is told the machine has (WINE_D3D_CONFIG=%s)\n", name, getenv( "WINEPS4_PHYS_MB" ),
               getenv( "WINE_D3D_CONFIG" ) );
    }
}

/* a DLL's name as overrides compare it: its length without a ".dll" ending (case is ignored by the callers) */
static size_t dll_name_len( const char *name, size_t len )
{
    return len > 4 && !strncasecmp( name + len - 4, ".dll", 4 ) ? len - 4 : len;
}

/* whether list ("a=n,b;b=d", a game's overrides) names the DLL tok */
static int dll_listed( const char *list, const char *tok )
{
    const size_t tok_len = dll_name_len( tok, strlen( tok ));

    while (*list)
    {
        const size_t len = strcspn( list, "=;" ), name_len = dll_name_len( list, len );

        if (name_len == tok_len && !strncasecmp( list, tok, tok_len )) return 1;
        list += strcspn( list, ";" );
        if (*list == ';') list++;
    }
    return 0;
}

/* (v01.33) A game's DLL overrides (its profile's [dlls]: the Library's game settings page) put in
 * WINEDLLOVERRIDES. Every entry already there keeps its DLLs but the game's ones (the desktop's
 * winemenubuilder.exe=d, Wine's own Direct3D with DXVK off): Wine's loader sorts the entries and finds either of
 * two for one name. dlls: "name=mode;name=mode" (Wine's letters: n,b, n, b, b,n, d) */
static void add_dll_overrides( const char *dlls, const char *program )
{
    const char *now = getenv( "WINEDLLOVERRIDES" ), *p = now ? now : "";
    char value[4096] = "";
    size_t used = 0;

    while (*p)
    {
        char entry[1024], kept[1024] = "", *mode, *tok, *save = NULL;
        size_t len = strcspn( p, ";" ), kept_len = 0;

        if (len >= sizeof(entry)) len = sizeof(entry) - 1;
        memcpy( entry, p, len );
        entry[len] = 0;
        p += strcspn( p, ";" );
        if (*p == ';') p++;
        if (!(mode = strchr( entry, '=' ))) continue;
        *mode++ = 0;
        for (tok = strtok_r( entry, ",", &save ); tok; tok = strtok_r( NULL, ",", &save ))
        {
            if (!*tok || dll_listed( dlls, tok )) continue;
            kept_len += (size_t)snprintf( kept + kept_len, sizeof(kept) - kept_len, "%s%s", kept_len ? "," : "", tok );
            if (kept_len >= sizeof(kept)) kept_len = sizeof(kept) - 1;
        }
        if (kept[0])
        {
            used += (size_t)snprintf( value + used, sizeof(value) - used, "%s%s=%s", used ? ";" : "", kept, mode );
            if (used >= sizeof(value)) used = sizeof(value) - 1;
        }
    }
    snprintf( value + used, sizeof(value) - used, "%s%s", used ? ";" : "", dlls );
    setenv( "WINEDLLOVERRIDES", value, 1 );
    logf_( "wineps4: process %d: %s: DLL overrides %s (WINEDLLOVERRIDES=%s)\n", (int)getpid(), program, dlls, value );
}

/* (v01.23) A program's own settings, from the Library's game settings page: /data/WinePS4/profiles/
 * <its file name, lower case>.ini, e.g. gtaiv.exe.ini. Applied as its process starts, before Wine and
 * the hang watch read their switches; the programs it starts inherit them (their environment):
 *   [env]   KEY=VALUE lines put in the environment over the desktop's (KEY= with nothing: removed);
 *           the game page writes WINEPS4_WINVER (ntdll's Windows version), WINEPS4_CPU_COUNT, DXVK_HUD,
 *           WINEPS4_DXVK and Settings > Diagnostics' per-program switches here
 *   [dxvk]  dxvk.conf lines (d3d9.maxFrameRate = 30), given to DXVK as DXVK_CONFIG ("; " between them)
 *   [dlls]  (v01.33) DLL overrides, name=mode (dinput8=n,b), put in WINEDLLOVERRIDES last (add_dll_overrides)
 *   [args]  (v01.53) launch options: the desktop's to read (shell/desktop.cpp launch), nothing here
 * Lines starting with '#' or ';' are comments. Settings > Apps > Per-game settings off (WINEPS4_PROFILES=0):
 * none is read. */
/* (v01.65) DXVK reads a variable of 260 characters or more as if it were not there, so a game with many options had none:
 * then they go in a file beside its settings (<exe>.dxvk.conf), which DXVK takes before a dxvk.conf in the game's folder */
static void long_dxvk_config( const char *profile, const char *options )
{
    char path[540], fresh[548], windows[548];
    size_t i, n = strlen( profile );
    FILE *f;
    int ok;

    if (n > 4 && !strcmp( profile + n - 4, ".ini" )) n -= 4;
    snprintf( path, sizeof(path), "%.*s.dxvk.conf", (int)n, profile );
    snprintf( fresh, sizeof(fresh), "%s.new", path );
    if ((f = fopen( fresh, "w" )))
    {
        fputs( "# WinePS4 writes this file as the game starts, from its settings\n", f );
        for (i = 0; options[i]; i++)
        {
            if (options[i] != ';') { fputc( options[i], f ); continue; }
            fputc( '\n', f );
            while (options[i + 1] == ' ') i++;
        }
        fputc( '\n', f );
        ok = !ferror( f );
        if (fclose( f )) ok = 0;
        if (ok && !rename( fresh, path ))
        {
            snprintf( windows, sizeof(windows), "Z:%s", path );
            for (i = 0; windows[i]; i++) if (windows[i] == '/') windows[i] = 0x5c;  /* (backslash) */
            own_env( "DXVK_CONFIG", NULL );
            own_env( "DXVK_CONFIG_FILE", windows );
            logf_( "wineps4: process %d: DXVK's options are %zu characters, too many for a variable: in %s\n",
                   (int)getpid(), strlen( options ), path );
            return;
        }
    }
    logf_( "wineps4: process %d: %s: %s; DXVK drops options of 260 characters and more\n", (int)getpid(), path, strerror( errno ) );
    own_env( "DXVK_CONFIG", options );
}

/* the game's [dlls], kept for after gpu_environment (whose Direct3D entries they go over) */
static char profile_dlls[2048], profile_program[256];
static int profile_stack_kb;  /* (v01.57) its [env] has WINEPS4_THREAD_STACK_KB, also with nothing: program_engine leaves it */

static void program_profile( const char *image )
{
    const char *slash = image ? strrchr( image, 0x5c /* backslash */ ) : NULL, *name, *off = getenv( "WINEPS4_PROFILES" );
    char path[512], line[1024], dxvk[2048] = "", dlls[2048] = "", *p;
    int section = 0, count = 0;  /* (section 1 [env], 2 [dxvk], 3 [dlls]) */
    size_t i, n;
    FILE *f;

    if (!image || (off && !strcmp( off, "0" ))) return;
    name = slash ? slash + 1 : ((slash = strrchr( image, '/' )) ? slash + 1 : image);
    n = (size_t)snprintf( path, sizeof(path), DATA_DIR "/profiles/" );
    for (i = 0; name[i] && n < sizeof(path) - 5; i++) path[n++] = (char)tolower( (unsigned char)name[i] );
    strcpy( path + n, ".ini" );
    if (!(f = fopen( path, "r" ))) return;
    while (fgets( line, sizeof(line), f ))
    {
        char *eq, *end = line + strlen( line );

        while (end > line && (end[-1] == '\n' || end[-1] == '\r' || end[-1] == ' ' || end[-1] == '\t')) *--end = 0;
        for (p = line; *p == ' ' || *p == '\t'; p++) {}
        if (!*p || *p == '#' || *p == ';') continue;
        if (*p == '[')
        {
            section = !strncasecmp( p, "[env]", 5 ) ? 1 : !strncasecmp( p, "[dxvk]", 6 ) ? 2 : !strncasecmp( p, "[dlls]", 6 ) ? 3 : 0;
            continue;
        }
        if (section == 3)  /* name=mode, spaces left out */
        {
            char entry[256];
            size_t n_out = 0;

            for (; *p && n_out < sizeof(entry) - 1; p++)
                if (*p != ' ' && *p != '\t') entry[n_out++] = *p;
            entry[n_out] = 0;
            if (strchr( entry, '=' ) > entry && strlen( dlls ) + n_out + 2 < sizeof(dlls))
            {
                if (dlls[0]) strcat( dlls, ";" );
                strcat( dlls, entry );
                count++;
            }
            continue;
        }
        if (section == 2)
        {
            if (strlen( dxvk ) + strlen( p ) + 3 < sizeof(dxvk))
            {
                if (dxvk[0]) strcat( dxvk, "; " );
                strcat( dxvk, p );
                count++;
            }
            continue;
        }
        if (section != 1 || !(eq = strchr( p, '=' )) || eq == p) continue;
        *eq = 0;
        for (end = eq; end > p && (end[-1] == ' ' || end[-1] == '\t'); end--) end[-1] = 0;
        own_env( p, eq[1] ? eq + 1 : NULL );
        if (!strcmp( p, "WINEPS4_THREAD_STACK_KB" )) profile_stack_kb = 1;
        count++;
    }
    fclose( f );
    if (dxvk[0])
    {
        const char *now = getenv( "DXVK_CONFIG" );
        char value[4096] = "";
        size_t used = 0;

        /* (v01.65: what the program that started this one had, without the options this one's settings name: they were
         * added again in each process, until DXVK dropped them all for their length) */
        while (now && *now)
        {
            const size_t all = strcspn( now, ";" );
            size_t key = strcspn( now, "=;" );
            const char *own;

            while (key && now[key - 1] == ' ') key--;
            for (own = dxvk; *own; own += strcspn( own, ";" ), own += *own ? strspn( own, "; " ) : 0)
                if (!strncasecmp( own, now, key ) && (own[key] == ' ' || own[key] == '=')) break;
            if (key && !*own && used + all + 3 < sizeof(value))
                used += (size_t)snprintf( value + used, sizeof(value) - used, "%.*s; ", (int)all, now );
            now += all;
            now += strspn( now, "; " );
        }
        snprintf( value + used, sizeof(value) - used, "%s", dxvk );
        if (strlen( value ) < 260) own_env( "DXVK_CONFIG", value );
        else long_dxvk_config( path, value );
    }
    if (dlls[0])
    {
        snprintf( profile_dlls, sizeof(profile_dlls), "%s", dlls );
        snprintf( profile_program, sizeof(profile_program), "%s", name );
    }
    if (getenv( "RADV_PS4_COMPUTE_UPLOAD" ))
        logf_( "wineps4: process %d: %s: RADV_PS4_COMPUTE_UPLOAD=%s\n",
               (int)getpid(), name, getenv( "RADV_PS4_COMPUTE_UPLOAD" ) );
    logf_( "wineps4: process %d: %s: per-game settings from %s (%d)%s%s\n", (int)getpid(), name, path, count,
           dxvk[0] ? ", DXVK_CONFIG=" : "", dxvk );
}

/* (v01.46) WINEPS4_DLL_FILES, for Wine's loader (dlls/ntdll/loader.c, ps4_replace_system_dll): files each loaded
 * in place of the system's copy of a DLL of its name (C:\windows\system32 or syswow64, or Wine's own where that
 * has no file); a copy next to the program still comes first. From the desktop's choices (shell/d3dversions.cpp),
 * for every program (env.txt) or a game's ([env] of its settings), so they pass on to the programs it starts:
 *   WINEPS4_USER_DLLS      the user's DLLs (/data/WinePS4/dlls) a game's settings use: console paths, ';' between
 *   WINEPS4_VKD3D_VERSION  a downloaded VKD3D-Proton: /data/WinePS4/d3d/<it>/x64 and x32 (d3d12, d3d12core)
 *   WINEPS4_DXVK_VERSION   a downloaded DXVK there, in place of the package's (the prefix's system32 and syswow64);
 *                          not with Wine's own Direct3D (WINEPS4_DXVK=0)
 * in that order (a user's DLL before a version's of its name; the loader takes the first of the process's
 * bitness). Wine takes its own copy of a DLL it has (d3d12, d3d10...) unless told native: each name gets n,b
 * unless the game's [dlls] has its own; DXVK's usual five have theirs in the registry (user_defaults, where
 * GTA IV keeps Wine's DXGI). Worked out again in every process. */
struct dll_files
{
    char list[8192];  /* Windows paths, ';' between */
    size_t used;
    unsigned int count;
};

static void dll_files_add( struct dll_files *files, const char *path, int override )
{
    static const char *const registry_dlls[] = { "d3d8", "d3d9", "d3d10core", "d3d11", "dxgi" };
    const char *base = strrchr( path, '/' );
    char windows[1024], name[64], *dot;
    struct stat st;
    size_t i, len;

    if (path[0] != '/' || strstr( path, ".." ) || strchr( path, ';' ) || stat( path, &st ) || !S_ISREG( st.st_mode )) return;
    if (snprintf( windows, sizeof(windows), "Z:%s", path ) >= (int)sizeof(windows)) return;
    for (i = 0; windows[i]; i++) if (windows[i] == '/') windows[i] = 0x5c;  /* (backslash) */
    len = strlen( windows );
    if (files->used + len + 2 >= sizeof(files->list)) return;
    files->used += (size_t)snprintf( files->list + files->used, sizeof(files->list) - files->used, "%s%s", files->used ? ";" : "", windows );
    files->count++;
    snprintf( name, sizeof(name), "%s", base ? base + 1 : path );
    for (i = 0; name[i]; i++) name[i] = (char)tolower( (unsigned char)name[i] );
    if ((dot = strrchr( name, '.' )) && !strcmp( dot, ".dll" )) *dot = 0;
    if (!override)
        for (i = 0; i < sizeof(registry_dlls) / sizeof(registry_dlls[0]); i++)
            if (!strcmp( name, registry_dlls[i] )) return;
    if (!name[0] || dll_listed( profile_dlls, name )) return;  /* (the game's [dlls] has its own, or it is there already) */
    len = strlen( profile_dlls );
    snprintf( profile_dlls + len, sizeof(profile_dlls) - len, "%s%s=n,b", len ? ";" : "", name );
}

/* a downloaded version's DLLs: /data/WinePS4/d3d/<version>/x64 and x32 */
static void dll_files_add_version( struct dll_files *files, const char *version, int override )
{
    static const char *const archs[] = { "x64", "x32" };
    char folder[512], path[1024];
    unsigned int i;

    if (!*version || strchr( version, '/' ) || version[0] == '.') return;
    for (i = 0; i < 2; i++)
    {
        DIR *d;
        struct dirent *e;

        snprintf( folder, sizeof(folder), DATA_DIR "/d3d/%s/%s", version, archs[i] );
        if (!(d = opendir( folder ))) continue;
        while ((e = readdir( d )))
        {
            const size_t len = strlen( e->d_name );

            if (len < 5 || strcasecmp( e->d_name + len - 4, ".dll" )) continue;
            snprintf( path, sizeof(path), "%s/%s", folder, e->d_name );
            dll_files_add( files, path, override );
        }
        closedir( d );
    }
}

static void dll_files_environment( const char *image )
{
    static struct dll_files files;
    const char *dxvk = getenv( "WINEPS4_DXVK" ), *v, *slash = image ? strrchr( image, 0x5c ) : NULL;
    char paths[4096], *p, *save = NULL;

    own_env( "WINEPS4_DLL_FILES", NULL );  /* (not the parent's: worked out again here) */
    files.used = 0;
    files.count = 0;
    files.list[0] = 0;
    if ((v = getenv( "WINEPS4_USER_DLLS" )) && *v)
    {
        snprintf( paths, sizeof(paths), "%s", v );
        for (p = strtok_r( paths, ";", &save ); p; p = strtok_r( NULL, ";", &save )) dll_files_add( &files, p, 1 );
    }
    if ((v = getenv( "WINEPS4_VKD3D_VERSION" )) && *v) dll_files_add_version( &files, v, 1 );
    if ((v = getenv( "WINEPS4_DXVK_VERSION" )) && *v && !(dxvk && !strcmp( dxvk, "0" ))) dll_files_add_version( &files, v, 0 );
    if (!files.count) return;
    own_env( "WINEPS4_DLL_FILES", files.list );
    if (!profile_program[0])
        snprintf( profile_program, sizeof(profile_program), "%s", slash ? slash + 1 : image ? image : "" );
    logf_( "wineps4: process %d: %s: %u DLL files in place of the system's (WINEPS4_DLL_FILES=%s)\n", (int)getpid(),
           profile_program, files.count, files.list );
}

/* whether WINEDLLOVERRIDES ("a,b=n;c=d") names the DLL */
static int dll_overridden( const char *name )
{
    const char *p = getenv( "WINEDLLOVERRIDES" );

    while (p && *p)
    {
        const char *end = p + strcspn( p, ";" ), *eq = p + strcspn( p, "=;" );

        while (p < eq)
        {
            size_t len = strcspn( p, ",=;" );
            const size_t name_len = dll_name_len( p, len );
            if (name_len == strlen( name ) && !strncasecmp( p, name, name_len )) return 1;
            p += len;
            if (*p++ != ',') break;
        }
        p = end + (*end == ';');
    }
    return 0;
}

/* The DLLs the user chose something for in Wine's own configuration (winecfg), for every program or this one: "a=x;b=x".
 * The variable goes over the registry in Wine's loader, so what is found by itself must not be put there for these. */
static void registry_dlls( const char *program, char *out, size_t size )
{
    static const char every[] = "[Software\\\\Wine\\\\DllOverrides]";
    char own[320], line[1024];
    size_t used = 0;
    int inside = 0;
    FILE *f;

    out[0] = 0;
    snprintf( own, sizeof(own), "[Software\\\\Wine\\\\AppDefaults\\\\%.200s\\\\DllOverrides]", program );
    if (!(f = fopen( PREFIX_DIR "/user.reg", "r" ))) return;
    while (fgets( line, sizeof(line), f ))
    {
        const char *name = line + 1;
        size_t len;

        if (line[0] == '[') inside = !strncasecmp( line, every, strlen( every ) ) || !strncasecmp( line, own, strlen( own ) );
        if (!inside || line[0] != '"') continue;
        if (*name == '*') name++;
        len = strcspn( name, "\"" );
        if (used + len + 4 >= size) break;
        used += (size_t)snprintf( out + used, size - used, "%.*s=x;", (int)len, name );
    }
    fclose( f );
}

/* The entries program_dlls put there in the program that started this one: each program's own folder and switch decide.
 * Before the program's own settings are read, which may name the same ones. */
static void drop_found_dlls( void )
{
    const char *found = getenv( "WINEPS4_FOUND_DLLS" ), *now = getenv( "WINEDLLOVERRIDES" ), *p;
    char value[4096] = "";
    size_t used = 0, len, n;

    if (!found) return;
    for (; now && *now; now += len + (now[len] == ';'))
    {
        len = strcspn( now, ";" );
        for (p = found; *p; p += n + (p[n] == ';'))
            if ((n = strcspn( p, ";" )) == len && !strncmp( p, now, len )) break;
        if (*p || !len || used + len + 2 > sizeof(value)) continue;
        used += (size_t)snprintf( value + used, sizeof(value) - used, "%s%.*s", used ? ";" : "", (int)len, now );
    }
    setenv( "WINEDLLOVERRIDES", value, 1 );
    unsetenv( "WINEPS4_FOUND_DLLS" );
}

/* (v01.65) What a game brings or is known to need, where neither its own settings nor Settings say anything about it:
 *   the DLLs beside it that Windows would load from there (ps4_game_dlls: mods, fan patches, its Visual C++ runtimes);
 *     Wine took its own, so a mod did nothing. WINEPS4_GAME_DLLS=0: off
 *   the settings below, from the notes of Proton and its fixes for single games. WINEPS4_GAME_FIXES=0: off */
static void program_dlls( const char *image )
{
    static const struct { const char *program, *dll; } known[] =
    {
        { "ShadowOfWar.exe", "amd_ags_x64=d" },  /* AMD's driver library, which finds no AMD driver here */
    };
    const char *own = getenv( "WINEPS4_GAME_DLLS" ), *fixes = getenv( "WINEPS4_GAME_FIXES" );
    char found[2048] = "", use[2048] = "", chosen[4096] = "", name[64], *tok, *save = NULL;
    const char *base = image, *p;
    unsigned int i;

    for (p = image; *p; p++) if (*p == '\\' || *p == '/') base = p + 1;
    if (!strcasecmp( base, "steam.exe" ) || ps4_is_web_helper( image )) return;  /* (Steam's own run with Wine's) */
    if (!own || strcmp( own, "0" )) ps4_game_dlls( image, found, sizeof(found) );
    for (i = 0; i < sizeof(known) / sizeof(known[0]); i++)
        if ((!fixes || strcmp( fixes, "0" )) && !strcasecmp( base, known[i].program ))
            snprintf( found + strlen( found ), sizeof(found) - strlen( found ), "%s%s", found[0] ? ";" : "", known[i].dll );
    if (found[0]) registry_dlls( base, chosen, sizeof(chosen) );
    for (tok = strtok_r( found, ";", &save ); tok; tok = strtok_r( NULL, ";", &save ))
    {
        snprintf( name, sizeof(name), "%.*s", (int)strcspn( tok, "=" ), tok );
        if (dll_listed( profile_dlls, name ) || dll_overridden( name ) || dll_listed( chosen, name )) continue;
        snprintf( use + strlen( use ), sizeof(use) - strlen( use ), "%s%s", use[0] ? ";" : "", tok );
    }
    if (!use[0]) return;
    add_dll_overrides( use, base );
    setenv( "WINEPS4_FOUND_DLLS", use, 1 );
}

static void program_fixes( const char *image )
{
    static const struct { const char *program, *name, *value; } known[] =
    {
        { "Saboteur.exe", "WINEPS4_CPU_COUNT", "4" },      /* does not start with more */
        { "speed2.exe", "WINEPS4_CPU_COUNT", "1" },        /* Need for Speed Underground 2: hangs with more */
        { "t6mp.exe", "WINE_HEAP_DELAY_FREE", "1" },       /* Black Ops II's multiplayer and zombies use freed memory */
        { "t6zm.exe", "WINE_HEAP_DELAY_FREE", "1" },
    };
    const char *on = getenv( "WINEPS4_GAME_FIXES" ), *base = image, *p;
    unsigned int i;

    if (on && !strcmp( on, "0" )) return;
    for (p = image; *p; p++) if (*p == '\\' || *p == '/') base = p + 1;
    for (i = 0; i < sizeof(known) / sizeof(known[0]); i++)
    {
        const char *now = getenv( known[i].name );

        if (strcasecmp( base, known[i].program ) || (now && *now)) continue;
        own_env( known[i].name, known[i].value );
        logf_( "wineps4: process %d: %s: %s=%s (known to need it; its settings say nothing about it)\n", (int)getpid(), base,
               known[i].name, known[i].value );
    }
}

static void program_priority( const char *image )
{
    const int priority = ps4_is_web_helper( image ) ? PS4_PRIO_WEB : PS4_PRIO_PROGRAM;
    const char *rr = getenv( "WINEPS4_THREADS_RR" );

    /* ps4_program_cores(): (v01.18) not called; its setting left in v01.17 (no effect), but a value saved
     * before stayed in env.txt and still kept programs to cores 0-5 */

    ps4_kit_set_new_thread_priority( priority );
    ps4_kit_set_thread_priority( priority );
    if (priority == PS4_PRIO_WEB)
        logf_( "wineps4: process %d: a launcher's web helper: below the games (priority %d)\n", (int)getpid(), priority );
    /* Windows gives threads of one priority turns (time slices) and code written for it counts on them:
     * a game's workers that spin or yield while another of them, ready on the same core, never ran (the
     * PS4's first in, first out keeps a busy thread on its core). Round robin gives every thread a turn
     * every few milliseconds, as the PS4 RPCS3 port's SPU threads have it (ps4-kit; WINEPS4_THREADS_RR=0:
     * as before) */
    if (!rr || strcmp( rr, "0" ))
    {
        const int set = ps4_kit_set_thread_policy( 3 );
        ps4_kit_set_new_thread_policy( 3 );
        if (set) logf_( "wineps4: process %d: round robin refused (0x%08x)\n", (int)getpid(), set );
    }
}

/* A program the desktop starts (Files, Recent, run.txt) works in its own folder, as Windows' Explorer starts
 * it: the file it was given (the .exe, or the .msi or .bat its helper runs) is the last argument that is an
 * existing file's Unix path. Wine takes a program's working directory from the Unix one when no Windows
 * program started it, and the app's is on no drive, so it was C:\windows: Worms (v00.80) looked for its
 * Default.cfg and CG\*.cg there and stood 10 s on each shader with a blank window. A program that a Windows
 * program starts is given its parent's choice by Wine, whatever this one is. */
static void program_folder( int argc, char **argv )
{
    struct stat st;
    char folder[1024], *slash;
    const char *given = getenv( "WINEPS4_WORKDIR" );
    int i;

    /* (v01.23) the Library's Start without Steam names the folder Steam would start the game in (its
     * launch option's working folder); not passed on to the programs this one starts */
    if (given && given[0] == '/')
    {
        if (chdir( given )) logf_( "wineps4: process %d: could not work in %s (%d)\n", (int)getpid(), given, errno );
        unsetenv( "WINEPS4_WORKDIR" );
        return;
    }
    for (i = argc - 1; i >= 1; i--)
    {
        if (argv[i][0] != '/' || strlen( argv[i] ) >= sizeof(folder)) continue;
        if (stat( argv[i], &st ) || !S_ISREG( st.st_mode )) continue;
        strcpy( folder, argv[i] );
        if (!(slash = strrchr( folder, '/' ))) return;
        slash[slash == folder] = 0;
        if (chdir( folder )) logf_( "wineps4: process %d: could not work in %s (%d)\n", (int)getpid(), folder, errno );
        return;
    }
}

/* (v01.57) What games of the program's engine need in its process (port/ps4_engine.c; its launch options are added where
 * it is started: shell/desktop.cpp launch, ntdll's NtCreateUserProcess), after its own settings, which go first */
static void program_engine( const char *image )
{
    struct ps4_engine engine;
    const char *stack, *file;
    char name[64];

    if (!image || !ps4_engine_detect( image, &engine )) return;
    ps4_engine_name( &engine, name, sizeof(name) );
    file = strrchr( engine.program, '/' ) + 1;
    if (engine.kind == PS4_ENGINE_UNREAL && !engine.launcher)  /* (v01.61) */
    {
        const int graphics = ps4_engine_graphics( image, &engine );
        logf_( "wineps4: process %d: %s: graphics settings for the PS4: %s\n", (int)getpid(), file,
               graphics > 0 ? "on" : graphics ? "not used, UserEngine.ini is the user's own" : "off" );
    }
    if (engine.launcher)
        logf_( "wineps4: process %d: %s: the launcher of %s\n", (int)getpid(), name, file );
    else if (!ps4_engine_on( image, &engine ))
        logf_( "wineps4: process %d: %s: %s, its engine's settings are off\n", (int)getpid(), file, name );
    else if ((stack = ps4_engine_stack_kb( &engine )) && !profile_stack_kb && !getenv( "WINEPS4_THREAD_STACK_KB" ))
    {
        setenv( "WINEPS4_THREAD_STACK_KB", stack, 1 );
        logf_( "wineps4: process %d: %s: %s: WINEPS4_THREAD_STACK_KB=%s (its settings say nothing about it)\n",
               (int)getpid(), file, name, stack );
    }
    else logf_( "wineps4: process %d: %s: %s\n", (int)getpid(), file, name );
}

/* (v01.65) The C library's extra heaps of 64 MiB, mapped while shaders are compiled, go back once they are empty: ps4-kit
 * does that when asked, and nothing did, so each stayed the program's until it ended. WINEPS4_HEAP_TRIM=0: so */
extern void ps4_heap_trim( void );

static void *heap_trim_thread( void *arg )
{
    sigset_t set;

    (void)arg;
    sigfillset( &set );  /* (no thread of Wine's: its signals are for others) */
    pthread_sigmask( SIG_BLOCK, &set, NULL );
    ps4_thread_name( "heap trim" );
    for (;;)
    {
        sleep( 5 );
        ps4_heap_trim();
    }
    return NULL;
}

static void start_heap_trim( void )
{
    const char *on = getenv( "WINEPS4_HEAP_TRIM" );
    pthread_attr_t attr;
    pthread_t thread;

    if (ps4_outside_process || (on && !strcmp( on, "0" ))) return;
    pthread_attr_init( &attr );
    pthread_attr_setstacksize( &attr, 64 << 10 );
    if (!pthread_create( &thread, &attr, heap_trim_thread, NULL )) pthread_detach( thread );
    pthread_attr_destroy( &attr );
}

/* (v01.65) for the GPU driver's hang report (Mesa's ac_ps4_drm.c) */
static char program_text[200] = "WinePS4 v" WINEPS4_VERSION;

const char *ac_ps4_program( void )
{
    return program_text;
}

static int program_main( int argc, char **argv )
{
    ps4_program_process = 1;
    if (argc >= 2) snprintf( program_text, sizeof(program_text), "WinePS4 v" WINEPS4_VERSION ", %s", argv[1] );
    setvbuf( stdout, NULL, _IONBF, 0 );  /* (wine.log and the Terminal, through the desktop's pipe) */
    setvbuf( stderr, NULL, _IONBF, 0 );
    if (!local_child) watch_lifeline();  /* (a local process watches its socket to the desktop) */
    if (argc < 2)
    {
        logf_( "wineps4: process %d: no program\n", (int)getpid() );
        ps4_process_exit_now( 1 );
    }
    if (ps4_outside_process)
        logf_( "wineps4: process %d: %s (outside the PS4's 7, budget %ld, regular flexible memory only)\n",
               (int)getpid(), argv[1], ps4_budget_id() );
    else logf_( "wineps4: process %d: %s\n", (int)getpid(), argv[1] );
    drop_found_dlls();  /* (v01.65) */
    program_profile( argv[1] );  /* (before anything reads a switch: the hang watch, the GPU's) */
    program_engine( argv[1] );
    ps4_thread_register();  /* for the hang dump; ntdll registers the threads it starts */
    ps4_start_hang_watch();
    gpu_environment( argv[1] );
    chromium_memory_margin( argv[1] );
    program_env( argv[1] );
    program_fixes( argv[1] );  /* (v01.65) */
    dll_files_environment( argv[1] );  /* (v01.46: before the overrides, which it adds to) */
    program_dlls( argv[1] );  /* (v01.65: before the game's own choices, which go over it) */
    if (profile_dlls[0]) add_dll_overrides( profile_dlls, profile_program );  /* (v01.33: last, over the others) */
    program_priority( argv[1] );
    program_guard( argv[1] );  /* (before Wine lays out the address space and starts threads) */
    start_heap_trim();
#ifndef WINEPS4_LITE
    if (!ps4_outside_process && !ps4_is_web_helper( argv[1] )) ps4_frame_report_start( argv[1] );  /* (Settings > Diagnostics > Frame rate report) */
#endif
    program_folder( argc, argv );
    __wine_main( argc, argv );
    ps4_process_exit_now( 0 );  /* (returning from main would be ps4-kit's exit: the whole app) */
}

int main( int argc, char **argv )
{
    pthread_t thread;
    pthread_attr_t attr;
    int kind, started_priority;

    ps4_kit_set_min_thread_stack( WINE_KERNEL_STACK_SIZE );
    if ((kind = ps4_local_child( argc, argv )))  /* the PS4 (or the desktop) started it: what to run comes from the desktop */
    {
        char **program_argv;
        int program_argc;

        if (!ps4_local_child_setup( kind == 2, &program_argc, &program_argv )) ps4_process_exit_now( 127 );
        local_child = 1;
        return program_main( program_argc, program_argv );
    }
    if (getenv( "WINESERVERSOCKET" ) || getenv( "WINEPS4_PROGRAM" )) return program_main( argc, argv );
    ps4_desktop_process = 1;

    /* the desktop: its threads above every program's (include/ps4_prio.h), before it starts any */
    started_priority = ps4_kit_thread_priority();
    ps4_kit_set_new_thread_priority( PS4_PRIO_DESKTOP );
    ps4_kit_set_thread_priority( PS4_PRIO_DESKTOP );

    /* the desktop: holds its lock (taken in static init unless the data folder wasn't there yet) */
    if (desktop_lock < 0)
    {
        mkdir( DATA_DIR, 0777 );
        is_program_process();
    }
    write_desktop_pid();  /* (before any program starts: the ones it starts itself tell by it) */
    open_start_log();
    open_log();
    ps4_start_step( "wine.log is open" );
    ps4_heartbeat_open();  /* (before any program starts: they watch the desktop by it) */
    ps4_kstate_log = kstate_log;
    ps4_dirs_reset();  /* (the processes' shared folder paths: none from the last session) */
    logf_( "wineps4: WinePS4 v" WINEPS4_VERSION " (Wine 11.0)\n" );
    logf_( "wineps4: console: %s, CPU %u MHz\n", sceKernelHasNeoMode() != 1 ? "PS4" :
           sceKernelIsNeoMode() == 1 ? "PS4 Pro in its own (NEO) mode, which the GPU driver doesn't describe" : "PS4 Pro as a base PS4",
           ps4_kit_cpu_mhz() );
    probe_fsgsbase();
    logf_( "wineps4: threads' priorities (256 highest, 767 lowest; the desktop started at %d): the freeze report %d, "
           "audio %d, wineserver %d, the desktop %d, programs %d, launchers' web helpers %d\n", started_priority,
           PS4_PRIO_REPORT, PS4_PRIO_AUDIO, PS4_PRIO_SERVER, PS4_PRIO_DESKTOP, PS4_PRIO_PROGRAM, PS4_PRIO_WEB );
    if (desktop_lock < 0)
        logf_( "wineps4: %s could not be locked: programs will take the system's memory\n", DESKTOP_LOCK_FILE );
    setenv( "HOME", DATA_DIR, 1 );
    setenv( "USER", "ps4", 1 );
    setenv( "WINEPREFIX", PREFIX_DIR, 1 );
    setenv( "WINELOADERNOEXEC", "1", 1 );  /* no re-exec through a preloader */
    setenv( "WINEDLLOVERRIDES", "winemenubuilder.exe=d", 0 );
    /* 32-bit programs in their process (WoW64), not through a 32-bit Wine loader the PS4 doesn't have:
     * without it Wine hands them to start.exe */
    setenv( "WINEARCH", "wow64", 0 );
    load_env_file();
    if (getenv( "WINEPS4_START_TRACE" ) && !strcmp( getenv( "WINEPS4_START_TRACE" ), "0" ))
    {
        ps4_start_step( "turned off" );
        if (start_log >= 0) close( start_log );
        start_log = -1;
    }
    ps4_start_step( "settings read" );
    if (start_failed)
    {
        logf_( "wineps4: the last start never drew a picture: " DATA_DIR "/start-failed.log\n" );
        ps4_shell_notice( "WinePS4's last start stopped before its first picture. What it did is in /data/WinePS4/start-failed.log" );
    }
    start_guard();
    ps4_sections_init();  /* (programs' sections in direct memory: the page they test, before any starts) */
    { void ps4_codeshare_probe_init( void ); ps4_codeshare_probe_init(); }
    { void ps4_call_probe( const char *who ); ps4_call_probe( "the desktop" ); }  /* (Settings > Diagnostics > Shared code test) */
    /* (Wine's stubs Chromium and Steam call all the time: 4000 of v00.60's 6000 lines of wine.log said
     * nothing but that; Settings > Diagnostics > Wine debug messages gives them all back) */
    setenv( "WINEDEBUG", "fixme-manipulation,fixme-dwmapi,fixme-appbar,fixme-media,fixme-bcrypt", 0 );
    set_computer_name();
    make_lifeline();
    setenv( "WINEPS4_PROGRAM", "1", 1 );  /* for the processes it starts (ps4_launch_program) */

    pthread_attr_init( &attr );
    pthread_attr_setstacksize( &attr, 1 << 20 );
    if (pthread_create( &thread, &attr, setup_thread, NULL )) logf_( "wineps4: could not start the setup thread\n" );
    pthread_attr_destroy( &attr );
    ps4_thread_register();  /* (the desktop's loop: the freeze report's first thread) */
    ps4_thread_name( "desktop" );
    start_freeze_watch();
    ps4_memory_guard_start();  /* (port/ps4_spawn_desk.c: the app's flexible memory) */
    start_heap_trim();
    ps4_start_step( "the desktop starts" );
    ps4_shell_run( NULL );  /* does not return */
    return 0;
}
