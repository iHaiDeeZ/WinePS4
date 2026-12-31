/* WinePS4: the desktop starts every program process.
 *
 * A process Wine starts (CreateProcess: ntdll's spawn_process) is not forked by the program that
 * asks for it: the program sends the command line, the environment and its descriptors (standard
 * input and output, the wineserver socket) to the desktop over /data/WinePS4/.spawn, and the
 * desktop has the PS4 start it as a local process of the app (below) and answers with its pid.
 * Started by the program, a process was left without a parent when that program ended first
 * (explorer.exe after window.exe, winemenubuilder after wineboot).
 *
 * Built with ps4_wine_compat.h: the kernel's (FreeBSD) msghdr, cmsghdr and sockaddr_un. */
#include "ps4_light.h"
#include "ps4_wine_compat.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

#include "../shell/shell.h"
#include "include/ps4_line.h"

#define SPAWN_SOCKET "/data/WinePS4/.spawn"
#define SPAWN_MAGIC  0x50533457  /* "W4SP" */
#define SPAWN_MAX    (1 << 20)   /* the strings, at most */

struct spawn_header
{
    uint32_t magic;
    uint32_t argc;       /* then argc strings: path and arguments */
    uint32_t envc;       /* then envc strings: the environment */
    uint32_t size;       /* bytes of all the strings */
    uint32_t fds;        /* descriptors sent with it, in this order: 1 = stdin, 2 = stdout, 4 = server */
    uint32_t pad;
};

extern pid_t ps4_spawn( const char *path, char **argv, char **envp, int fd0, int fd1 );
extern void ps4_section_probe( void );  /* (port/ps4_wine_vm.c) */
extern void ps4_child_started( int pid, const char *image );
extern void ps4_thread_name( const char *name );  /* (port/ps4_kstate.c) */
extern void ps4_touch_stack( size_t size );

/* held while the desktop forks: no child gets a descriptor received for another one */
pthread_mutex_t ps4_spawn_lock = PTHREAD_MUTEX_INITIALIZER;

static int write_all( int fd, const void *data, size_t size )
{
    const char *p = data;
    while (size)
    {
        ssize_t n = write( fd, p, size );
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return 0;
        p += n, size -= n;
    }
    return 1;
}

static int read_all( int fd, void *data, size_t size )
{
    char *p = data;
    while (size)
    {
        ssize_t n = read( fd, p, size );
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return 0;
        p += n, size -= n;
    }
    return 1;
}

static void socket_address( struct sockaddr_un *addr )
{
    memset( addr, 0, sizeof(*addr) );
    addr->sun_len = sizeof(*addr);
    addr->sun_family = AF_UNIX;
    strcpy( addr->sun_path, SPAWN_SOCKET );
}

/* --- Local processes: the PS4's own processes of the app ----------------------------------------
 *
 * The desktop has the PS4 start each program (sceSystemServiceAddLocalProcess): /app0/wineps4.bin as
 * a local process of WinePS4, which the system suspends and ends together with the app. Forked by the
 * desktop instead (v00.20-v00.42), the programs were processes the system knew nothing of, using the
 * app's direct memory and GPU space: closing the app from the PS4 menu tore those down under them
 * (kernel log: "Fatal trap 12: page fault while in kernel mode"), then could not unmount the app's
 * files they still held ("still in use", retried for ever): the PS4 was stuck until turned off.
 *
 * The system hands the new process one socket (sceSystemServiceGetParentSocket) and nothing else: no
 * environment, no other descriptors. Over it the child says HELLO (its pid), the desktop sends the
 * arguments, the environment and the descriptors (standard input, output and error, the wineserver
 * socket), the child says READY, runs the program and says EXIT (its code) as it ends; the end of the
 * socket tells either side that the other is gone. When the PS4 refuses local processes, the desktop
 * forks the programs as before (and wine.log says so).
 *
 * Past the PS4's 7 (the most local processes an app has: 0x80aa0008 for the 8th, v00.43): processes
 * the desktop starts itself, outside the system's own of the app (port/ps4_wine_port.c's
 * ps4_spawn_outside), with the same hand-off over a socket of their own (descriptor 3). Windows'
 * background programs and helpers start there first (background_programs), so the 7 stay for the
 * programs and games; any program when the 7 run. Forked processes with the app's direct memory
 * brought the PS4 down when it suspended and closed the app (v00.30-00.42): these take regular
 * flexible memory only (port/ps4_main.c, ps4_kit_configure_heap; port/ps4_wine_vm.c), and end the
 * moment the desktop does (their socket's end). Settings > Apps turns them off (WINEPS4_OUTSIDE=0). */

#define LOCAL_ARG        "--wineps4-local"  /* the argument the PS4 starts a local process with */
#define OUTSIDE_ARG      "--wineps4-outside" /* the one the desktop starts a process outside the 7 with */
#define LOCAL_MAGIC      0x504c3457         /* "W4LP": the desktop's hand-off */
#define MSG_HELLO        0x4f4c4548         /* "HELO", the pid */
#define MSG_READY        0x59444552         /* "REDY" */
#define MSG_EXIT         0x54495845         /* "EXIT", the exit code (port/ps4_wine_port.c) */
#define MSG_STATS        0x54415453         /* "STAT", then struct local_stats: every second, for Task Manager */
#define MSG_END_ME       0x454d444e         /* "NDME", the exit code: a program that used the GPU, waiting to be
                                               ended by the system (port/ps4_wine_port.c, v00.79) */
#define MAX_PROCS        48                 /* local (SCE_LNC_UTIL_MAX_LOCAL_PROCESS_NUM: 16) and outside */
#define LOCAL_TIMEOUT_MS 15000

struct local_msg
{
    uint32_t magic;
    int32_t value;
};

struct local_stats
{
    uint64_t cpu_us;  /* the process's CPU time */
    uint64_t memory;  /* what its memory layer has backed (port/ps4_wine_vm.c) */
    uint64_t pool;    /* outside the 7: the memory all of those share, free (the kernel's figure) */
    uint64_t flexible, shared;  /* its flexible and shared mappings, every 5 s (port/ps4_kstate.c) */
    uint32_t flags;   /* STATS_* */
    uint32_t reserved;
};

/* the program opened a game controller (XInput, DirectInput, raw HID: ntdll's NtCreateFile): the desktop
 * gives it the PS4's controllers while its window is in front (v00.72) */
#define STATS_CONTROLLER 0x1

/* A process outside the 7 starts only while the memory they share with the PS4 has room for it: 75
 * to 115 MiB each in the PS4's own count (v00.52), and the PS4 keeps 128 MiB of it (port/
 * ps4_wine_vm.c). v00.51 ran it out by the fourth (rpcss.exe and steamservice.exe did not start);
 * v00.52 took it to 13 MiB, and a new local process could not start its C library: the PS4 closed
 * the app. Without the room the program goes among the 7. */
#define OUTSIDE_MIN_POOL PS4_LIGHT_POOL_START
/* the app's free direct memory (beyond what's kept for it) under which a new program is tried outside
 * the 7 first (ps4_wine_vm.c) */
#define LOW_DIRECT_MEMORY (384ull << 20)
extern unsigned long long ps4_vm_direct_free( void );
extern unsigned long long ps4_vm_direct_run( void );
extern unsigned long long ps4_vm_direct_total_free( void );
extern int ps4_shell_presents( int pid );  /* (shell/winwindows.cpp) */
static uint64_t outside_pool = ~0ull;  /* the last figure one of them sent */

extern int ps4_outside_process;
int32_t sceKernelAvailableFlexibleMemorySize( size_t *size );

int sceSystemServiceAddLocalProcess( int app_id, const char *path, const char *const *argv, const void *param );
int sceSystemServiceKillLocalProcess( int app_id, int local_id );
int sceSystemServiceGetAppIdOfBigApp( void );
int sceSystemServiceGetParentSocket( void );

extern void ps4_process_ended( int pid, int code );
extern void ps4_process_exit_now( int status ) __attribute__((noreturn));
extern void ps4_shell_notice( const char *text );
extern pid_t ps4_spawn_outside( const char *path, char **argv, char **envp, int control, int leave_budget );
extern int ps4_control_fd;

static pthread_mutex_t locals_lock = PTHREAD_MUTEX_INITIALIZER;
static struct
{
    int local_id, pid, control, code;  /* local_id -1: a process outside the PS4's 7 */
    int ended_by_system;         /* MSG_END_ME: the system was asked to end it (no second kill at its end) */
    int held;                    /* (v01.62) a launcher's window that waits, nothing loaded (light mode) */
    long started;                /* when (now_s) */
    char image[260];             /* the program (argv[1]: a Windows or Unix path) */
    struct local_stats stats;    /* the last it sent */
} locals[MAX_PROCS];
static int local_count;
static int local_state;            /* 0: not tried yet, 1: the PS4 starts them, -1: refused */
static int outside_state;          /* processes outside the 7: 0 not tried yet, 1 they start, -1 they don't */
static int outside_budget = 1;     /* they leave the app's budget (0: their exec failed that way) */
static int app_id = -1;
static int wake[2] = { -1, -1 };   /* wakes the monitor when a process is added */
static pthread_once_t monitor_once = PTHREAD_ONCE_INIT;

/* the pids started outside the 7 (their sockets tell their ends: the reaper leaves them alone) */
static int outside_pids[64];
static unsigned int outside_next;

/* a message from fd within timeout_ms: 1, or 0 (nothing in time, or the socket's end) */
static int read_msg( int fd, struct local_msg *msg, int timeout_ms )
{
    struct pollfd pfd = { fd, POLLIN, 0 };
    int ret;

    while ((ret = poll( &pfd, 1, timeout_ms )) == -1 && errno == EINTR) ;
    return ret == 1 && read_all( fd, msg, sizeof(*msg) );
}

/* --- ending programs (v01.64) ------------------------------------------------------------------------------------
 *
 * sceSystemServiceKillLocalProcess waits until the process is gone. One of its threads may wait in the kernel for
 * ever (a page fault with the PS4's memory gone), and so did the call: OPTIONS + the touch pad's button on Steam's
 * window stopped the whole desktop (v01.63). These threads make it, and nobody waits for them. */
#define ENDERS 4
#define END_QUEUE 128
static struct { int id, pid; } end_queue[END_QUEUE];
static unsigned int end_first, end_count;
static pthread_mutex_t end_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t end_cond = PTHREAD_COND_INITIALIZER;
static pthread_once_t enders_once = PTHREAD_ONCE_INIT;
int ps4_ending;  /* WinePS4 closes: no program starts any more (ps4_main.c) */

static void *ender( void *arg )
{
    (void)arg;
    ps4_thread_register();
    ps4_thread_name( "ender" );
    for (;;)
    {
        int id, pid;

        pthread_mutex_lock( &end_lock );
        while (!end_count) pthread_cond_wait( &end_cond, &end_lock );
        id = end_queue[end_first].id;
        pid = end_queue[end_first].pid;
        end_first = (end_first + 1) % END_QUEUE;
        end_count--;
        pthread_mutex_unlock( &end_lock );
        if (id >= 0) sceSystemServiceKillLocalProcess( app_id, id );
        if (pid > 0) kill( pid, SIGKILL );
    }
    return NULL;
}

static void start_enders( void )
{
    pthread_t thread;
    int i;

    for (i = 0; i < ENDERS; i++)
        if (!pthread_create( &thread, NULL, ender, NULL )) pthread_detach( thread );
}

/* id: the system's number of it (-1: outside the 7); pid: 0 when it ends by itself */
static void end_process( int id, int pid )
{
    int queued = 0;

    if (id < 0)
    {
        if (pid > 0) kill( pid, SIGKILL );
        return;
    }
    pthread_once( &enders_once, start_enders );
    pthread_mutex_lock( &end_lock );
    if (end_count < END_QUEUE)
    {
        end_queue[(end_first + end_count) % END_QUEUE].id = id;
        end_queue[(end_first + end_count++) % END_QUEUE].pid = pid;
        queued = 1;
        pthread_cond_signal( &end_cond );
    }
    pthread_mutex_unlock( &end_lock );
    if (!queued && pid > 0) kill( pid, SIGKILL );
}
/* --- (ending programs) --- */

/* a message on a local process's socket: its figures, its exit code, or its end */
static void control_event( int fd )
{
    struct local_msg msg;
    struct local_stats stats;
    unsigned long long memory;
    ssize_t got;
    int i, pid, code, local_id, have_stats = 0, end_id = -1, ended_by_system;

    while ((got = read( fd, &msg, sizeof(msg) )) == -1 && errno == EINTR) ;
    if (got > 0 && got < (ssize_t)sizeof(msg) && read_all( fd, (char *)&msg + got, sizeof(msg) - got )) got = sizeof(msg);
    if (got == sizeof(msg) && msg.magic == MSG_STATS) have_stats = read_all( fd, &stats, sizeof(stats) );
    pthread_mutex_lock( &locals_lock );
    for (i = 0; i < local_count && locals[i].control != fd; i++) ;
    if (i == local_count || got > 0)
    {
        if (i < local_count && got == sizeof(msg) && msg.magic == MSG_EXIT) locals[i].code = msg.value;
        /* A program that used the GPU ends by the system's hand, while it is alive (v00.79): one that ended by
         * itself, the system's kill (below) coming after it, made the PS4 log "Game Close detected" and reset
         * its compositor under the GPU address space all the app's processes share; the game Worms' OpenGL
         * launcher had just started was drawing in it, and the kernel faulted (v00.77, v00.78). Iron Snout,
         * killed while alive in v00.69, ended cleanly. */
        if (i < local_count && got == sizeof(msg) && msg.magic == MSG_END_ME)
        {
            locals[i].code = msg.value;
            if (locals[i].local_id >= 0 && !locals[i].ended_by_system)
            {
                locals[i].ended_by_system = 1;
                end_id = locals[i].local_id;
                pid = locals[i].pid;
            }
        }
        if (i < local_count && have_stats)
        {
            locals[i].stats = stats;
            if (locals[i].local_id < 0 && stats.pool) outside_pool = stats.pool;
        }
        pthread_mutex_unlock( &locals_lock );
        if (end_id >= 0)
        {
            end_process( end_id, 0 );
            fprintf( stderr, "wineps4: process %d used the GPU: ended by the system\n", pid );
        }
        return;
    }
    pid = locals[i].pid;
    code = locals[i].code;
    local_id = locals[i].local_id;
    memory = locals[i].stats.memory;
    ended_by_system = locals[i].ended_by_system;
    close( fd );
    locals[i] = locals[--local_count];
    pthread_mutex_unlock( &locals_lock );
    if (local_id >= 0 && !ended_by_system)
        end_process( local_id, 0 );  /* (its entry, if the system still has one) */
    else
    {
        kill( pid, SIGKILL );  /* (a socket closed early: what is left of it) */
        if (local_id < 0) outside_pool = ~0ull;  /* (its memory is free again: the next figure tells) */
        fprintf( stderr, "wineps4: process %d%s had backed %llu MiB of Wine's memory\n", pid,
                 local_id < 0 ? " outside the 7" : "", memory >> 20 );
    }
    ps4_process_ended( pid, code );
}

/* the desktop: every local process's socket, for its end */
static void *local_monitor( void *arg )
{
    struct pollfd fds[MAX_PROCS + 1];
    char buf[16];
    int n, i;

    ps4_thread_register();  /* (the freeze report's) */
    ps4_thread_name( "spawn monitor" );
    for (;;)
    {
        fds[0].fd = wake[0];
        fds[0].events = POLLIN;
        fds[0].revents = 0;
        pthread_mutex_lock( &locals_lock );
        for (i = 0, n = 1; i < local_count; i++, n++)
        {
            fds[n].fd = locals[i].control;
            fds[n].events = POLLIN;
            fds[n].revents = 0;
        }
        pthread_mutex_unlock( &locals_lock );
        if (poll( fds, n, -1 ) <= 0) continue;
        if (fds[0].revents) read( wake[0], buf, sizeof(buf) );
        for (i = 1; i < n; i++)
            if (fds[i].revents) control_event( fds[i].fd );
    }
    return NULL;
}

static void start_monitor( void )
{
    pthread_t thread;

    if (pipe( wake ) == -1) return;
    fcntl( wake[0], F_SETFD, FD_CLOEXEC );
    fcntl( wake[1], F_SETFD, FD_CLOEXEC );
    if (!pthread_create( &thread, NULL, local_monitor, NULL )) pthread_detach( thread );
}

/* settings the desktop changes while programs run (Settings: the frame counter): every new process gets the
 * desktop's value of these, whatever its parent had (a game Steam starts has Steam's environment) */
#define HOLD_ENV "WINEPS4_WEB_HOLD=1"  /* (v01.62) a held window's: it waits (Wine's ntdll/unix/server.c) */
static const char *const live_env[] = { "DXVK_HUD", "WINEPS4_THREADS_RR", "WINEPS4_GUARD",
    /* (v01.65's, to compare a game with and without them while Steam stays open) */
    "WINEPS4_PEEK_YIELD", "WINEPS4_GL_PACK_INVERT", "WINEPS4_SHADER_FIRST", "WINEPS4_FIRST_PRIORITY", "WINEPS4_DINPUT_POLL",
    "WINEPS4_HEAP_TRIM", "WINEPS4_DIRECT_LAST_MB",
    "WINEPS4_CHILD_ENV", "WINEPS4_GAME_DLLS", "WINEPS4_GAME_FIXES" };

static int live_env_var( const char *var )
{
    unsigned int i;
    for (i = 0; i < sizeof(live_env) / sizeof(live_env[0]); i++)
    {
        const size_t len = strlen( live_env[i] );
        if (!strncmp( var, live_env[i], len ) && var[len] == '=') return 1;
    }
    return 0;
}

static int skip_env( const char *var )  /* the child's own (the lifeline is the forked ones'), the live ones */
{
    return !strncmp( var, "WINESERVERSOCKET=", 17 ) || !strncmp( var, "WINEPS4_LIFELINE=", 17 ) ||
           !strncmp( var, HOLD_ENV, sizeof(HOLD_ENV) - 2 ) || live_env_var( var );
}

/* the desktop's live settings as "KEY=value" (static strings; n of them) */
static int live_env_values( char out[][256] )
{
    unsigned int i;
    int n = 0;
    for (i = 0; i < sizeof(live_env) / sizeof(live_env[0]); i++)
    {
        const char *value = getenv( live_env[i] );
        if (value && *value) snprintf( out[n++], 256, "%s=%s", live_env[i], value );
    }
    return n;
}

/* Windows' background programs and the helpers of programs: outside the PS4's 7 first */
static const char *const background_programs[] =
{
    /* Windows' services, and the tools installers and scripts run */
    "services.exe", "winedevice.exe", "plugplay.exe", "svchost.exe", "rpcss.exe", "dllhost.exe",
    "msiexec.exe", "conhost.exe", "spoolsv.exe", "tabtip.exe", "werfault.exe", "wusa.exe",
    "cmd.exe", "rundll32.exe", "regsvr32.exe", "reg.exe", "sc.exe", "net.exe", "schtasks.exe",
    "taskkill.exe", "tasklist.exe", "timeout.exe", "ping.exe", "ipconfig.exe", "netsh.exe",
    "hostname.exe", "whoami.exe", "where.exe", "find.exe", "findstr.exe", "attrib.exe", "xcopy.exe",
    "expand.exe", "extrac32.exe", "icacls.exe", "cacls.exe", "fsutil.exe", "cscript.exe",
    "wscript.exe", "certutil.exe", "systeminfo.exe", "wmic.exe", "powershell.exe",
    /* Steam's (x86launcher.exe: half a second as a 32-bit game starts, when the app's flexible memory
     * is what the game needs: v00.63 to v00.65 ran out of it then) */
    "steamservice.exe", "steamerrorreporter.exe", "steamerrorreporter64.exe", "x86launcher.exe",
    /* Chrome's: Google's updater, crash handlers */
    "updater.exe", "googleupdate.exe", "googlecrashhandler.exe", "googlecrashhandler64.exe",
    "crashpad_handler.exe", "elevation_service.exe", "notification_helper.exe",
    /* games' crash reporters */
    "unitycrashhandler32.exe", "unitycrashhandler64.exe", "crashreportclient.exe", "bssndrpt.exe",
    "bssndrpt64.exe", "crashsender1403.exe",
    NULL
};

static int outside_allowed( void )
{
    const char *env = getenv( "WINEPS4_OUTSIDE" );
    return outside_state >= 0 && (!env || strcmp( env, "0" ));
}

static int background_program( const char *image )
{
    const char *name = image, *p;
    int i;

    for (p = image; *p; p++)
        if (*p == '\\' || *p == '/') name = p + 1;
    for (i = 0; background_programs[i]; i++)
        if (!strcasecmp( name, background_programs[i] )) return 1;
    return 0;
}

/* The app's image a program's process runs. Windows' background programs, explorer, wineboot and
 * launchers (Steam and its web helper: Chromium draws with --disable-gpu here) draw no 3D: they run
 * /app0/wineps4-lite.bin, the app without the GPU's driver (Mesa), whose code and tables are about half
 * of the image, which every process maps whole into the memory the app's processes share (v00.72; FW
 * 5.05's left 168 MiB after two processes, #10). Games and other programs run the whole image.
 * WINEPS4_LITE=0: every process the whole one. */
#define FULL_IMAGE "/app0/wineps4.bin"
#define LITE_IMAGE "/app0/wineps4-lite.bin"
static const char *const lite_programs[] =
{
    "explorer.exe", "wineboot.exe", "steam.exe", "steamwebhelper.exe", "epicgameslauncher.exe",
    "epicwebhelper.exe", "galaxyclient.exe", "galaxyclient helper.exe", NULL
};

int ps4_is_web_helper( const char *image );

static const char *program_image_file( const char *image )
{
    static int lite = -1;  /* (the package has it, and it isn't turned off) */
    const char *name = image, *p, *off;
    int i;

    if (lite < 0)
    {
        off = getenv( "WINEPS4_LITE" );
        lite = (!off || strcmp( off, "0" )) && !access( LITE_IMAGE, R_OK );
    }
    if (!lite) return FULL_IMAGE;
    for (p = image; *p; p++)
        if (*p == '\\' || *p == '/') name = p + 1;
    if (background_program( image ) || ps4_is_web_helper( image )) return LITE_IMAGE;
    for (i = 0; lite_programs[i]; i++)
        if (!strcasecmp( name, lite_programs[i] )) return LITE_IMAGE;
    return FULL_IMAGE;
}

/* a pid started outside the 7 (the reaper leaves its end to its socket) */
int ps4_outside_child( int pid )
{
    unsigned int i;

    for (i = 0; i < sizeof(outside_pids) / sizeof(outside_pids[0]); i++)
        if (outside_pids[i] == pid) return 1;
    return 0;
}

/* how many run outside the 7 now */
static int outside_count( void )
{
    int i, n = 0;

    for (i = 0; i < local_count; i++) n += locals[i].local_id < 0;
    return n;
}

/* The PS4 starts a local process of the app, and it says HELLO: 1, with *sock (the desktop's end of
 * its socket), *id and *pid; 0: it did not answer; -1: the PS4 runs 7 (0x80aa0008); -2: it starts
 * none for the app (the first one refused). */
static int start_local( const char *bin, int *sock, int *id_out, int *pid_out )
{
    static const char *const local_argv[] = { LOCAL_ARG, NULL };
    uint32_t param[0x8c / 4];
    struct local_msg msg;
    int sv[2], id;

    if (socketpair( AF_UNIX, SOCK_STREAM, 0, sv ) == -1) return 0;
    fcntl( sv[0], F_SETFD, FD_CLOEXEC );
    fcntl( sv[1], F_SETFD, FD_CLOEXEC );

    /* the request as the PS4's own PS2 emulator makes it: size, the child's socket, crash reports */
    memset( param, 0, sizeof(param) );
    param[0] = sizeof(param);
    param[1] = sv[1];
    param[2] = 1;
    id = sceSystemServiceAddLocalProcess( app_id, bin, local_argv, param );
    if (id < 0)
    {
        fprintf( stderr, "wineps4: the PS4 did not start a local process (0x%08x)%s\n", id,
                 local_state ? "" : ": programs are forked (close the app with Power > Exit only)" );
        close( sv[0] );
        close( sv[1] );
        if (local_state) return -1;  /* (0x80aa0008: 7 already run, the most an app has) */
        local_state = -1;
        return -2;
    }
    /* HELLO: it runs (our copy of its socket is kept until then: a unix socket whose every
     * descriptor is in flight can arrive emptied) */
    if (!read_msg( sv[0], &msg, LOCAL_TIMEOUT_MS ) || msg.magic != MSG_HELLO)
    {
        fprintf( stderr, "wineps4: local process %d did not answer\n", id );
        end_process( id, 0 );  /* (v01.65: on the thread for it; the PS4 can take seconds over this) */
        close( sv[0] );
        close( sv[1] );
        if (local_state) return 0;
        local_state = -1;  /* (the first one: the PS4 starts them, but not this way) */
        return -2;
    }
    close( sv[1] );
    *sock = sv[0];
    *id_out = id;
    *pid_out = msg.value;
    return 1;
}

/* The desktop starts a process outside the PS4's 7 (/app0/wineps4.bin OUTSIDE_ARG, its socket as
 * descriptor 3, out of the app's budget), and it says HELLO: 1, with *sock and *pid. The first that
 * fails is tried again in the app's budget; when that fails too, none start outside any more. */
static int start_outside( const char *bin, int *sock, int *pid_out )
{
    char *outside_argv[] = { (char *)bin, (char *)OUTSIDE_ARG, NULL };
    static char *no_env[] = { NULL };
    struct local_msg msg;
    int sv[2], pid;

    if (outside_allowed() && outside_pool < OUTSIDE_MIN_POOL)
    {
        char text[512];
        int i, len;

        /* (written once the lock is let go: a full log pipe must not hold it, Task Manager and the
         * Performance log take it from the desktop's loop) */
        len = snprintf( text, sizeof(text), "wineps4: the memory the processes outside the PS4's 7 share has %llu MiB free: "
                        "this one starts among the 7 (Wine's memory outside:", (unsigned long long)(outside_pool >> 20) );
        pthread_mutex_lock( &locals_lock );
        for (i = 0; i < local_count && len < (int)sizeof(text) - 32; i++)
            if (locals[i].local_id < 0)
                len += snprintf( text + len, sizeof(text) - len, " %d %llu MiB", locals[i].pid,
                                 (unsigned long long)(locals[i].stats.memory >> 20) );
        pthread_mutex_unlock( &locals_lock );
        fprintf( stderr, "%s)\n", text );
        return 0;
    }
    while (outside_allowed())
    {
        if (socketpair( AF_UNIX, SOCK_STREAM, 0, sv ) == -1) return 0;
        fcntl( sv[0], F_SETFD, FD_CLOEXEC );
        fcntl( sv[1], F_SETFD, FD_CLOEXEC );
        pid = ps4_spawn_outside( outside_argv[0], outside_argv, no_env, sv[1], outside_budget );
        close( sv[1] );  /* (the child has it as its 3: its end is the socket's end) */
        if (pid > 0)
        {
            outside_pids[outside_next++ % (sizeof(outside_pids) / sizeof(outside_pids[0]))] = pid;
            if (read_msg( sv[0], &msg, LOCAL_TIMEOUT_MS ) && msg.magic == MSG_HELLO)
            {
                if (outside_state != 1)
                    fprintf( stderr, "wineps4: processes past the PS4's 7 start outside it (%s)\n",
                             outside_budget ? "each out of the app's budget" : "in the app's budget" );
                outside_state = 1;
                *sock = sv[0];
                *pid_out = pid;
                return 1;
            }
            kill( pid, SIGKILL );
        }
        fprintf( stderr, "wineps4: a process outside the PS4's 7 did not start (%s%s)\n",
                 pid > 0 ? "no answer" : strerror( errno ), outside_budget ? ", out of the app's budget" : "" );
        close( sv[0] );
        if (outside_state == 1) return 0;  /* (they did before: this one only) */
        if (outside_budget) outside_budget = 0;  /* again, in the app's budget */
        else outside_state = -1;
    }
    return 0;
}

/* --- a helper less when the PS4's own memory is nearly gone (v01.64) ---------------------------------------------- */

/* which one goes first: a window that waits, a console's host, Steam's service, another helper; 0: never (Windows
 * itself). Any of them is less than a PS4 that stands still. */
static int pool_rank( const char *image, int held )
{
    const char *name = image, *p;

    for (p = image; *p; p++) if (*p == '\\' || *p == '/') name = p + 1;
    if (held) return 4;
    if (!strcasecmp( name, "conhost.exe" )) return 3;
    if (!strcasecmp( name, "steamservice.exe" )) return 2;
    if (!strcasecmp( name, "services.exe" ) || !strcasecmp( name, "winedevice.exe" ) || !strcasecmp( name, "rpcss.exe" ) ||
        !strcasecmp( name, "plugplay.exe" ) || !strcasecmp( name, "wineboot.exe" )) return 0;
    return 1;
}

/* the one outside the 7 to end now (the newest of its kind), 0: none */
static int pool_victim( char *name, size_t size )
{
    int i, best = 0, pid = 0;

    pthread_mutex_lock( &locals_lock );
    for (i = 0; i < local_count; i++)
    {
        const int rank = locals[i].local_id < 0 ? pool_rank( locals[i].image, locals[i].held ) : 0;

        if (!rank || rank < best) continue;
        best = rank;
        pid = locals[i].pid;
        snprintf( name, size, "%s", locals[i].image );
    }
    pthread_mutex_unlock( &locals_lock );
    return pid;
}

/* twice a second: under PS4_LIGHT_POOL_LOW for 2 s, one ends, the next after 3 s if that wasn't enough */
static void *pool_guard( void *arg )
{
    char name[260];
    int low = 0, told = 0, pid;

    (void)arg;
    ps4_thread_register();
    ps4_thread_name( "pool guard" );
    for (;;)
    {
        unsigned long long pool;

        nanosleep( &(struct timespec){ 0, 500000000 }, NULL );
        pool = __atomic_load_n( &outside_pool, __ATOMIC_RELAXED );
        if (pool >= PS4_LIGHT_POOL_LOW) { low = told = 0; continue; }
        if (++low < 4) continue;
        if ((pid = pool_victim( name, sizeof(name) )))
        {
            kill( pid, SIGKILL );  /* (not the system's to end: it may stand already) */
            fprintf( stderr, "wineps4: the PS4's own memory is down to %llu MiB: %s (process %d) ended\n", pool >> 20, name, pid );
            low = -2;
        }
        else if (!told++) fprintf( stderr, "wineps4: the PS4's own memory is down to %llu MiB, and no helper to end\n", pool >> 20 );
    }
    return NULL;
}

/* --- light mode (v01.62; Settings > Apps > Light mode while games run, WINEPS4_LIGHT_MODE=0: off) -----------------
 *
 * What runs beside a game is ended or held, and an installer gets the memory and the places it needs: what
 * is decided is include/ps4_light.h's. Only Steam's and Epic's windows: a game's own web views are the game's. */

int ps4_is_web_helper( const char *image );
int ps4_is_game_image( const char *image );
static const char *image_name( const char *image );
static int light_game;          /* the running game's pid (0: none; the light mode's thread writes it) */
static long window_ended = -1;  /* when a launcher's window was last ended for room (now_s) */

static long now_s( void )
{
    struct timespec now;
    clock_gettime( CLOCK_MONOTONIC, &now );
    return now.tv_sec;
}

static int light_mode( void )
{
    const char *off = getenv( "WINEPS4_LIGHT_MODE" ), *wait = getenv( "WINEPS4_WEB_HELPER_WAIT" );
    return (!off || strcmp( off, "0" )) && (!wait || strcmp( wait, "0" ));
}

static int is_launcher_window( const char *image )
{
    return !strcasecmp( image_name( image ), "steamwebhelper.exe" ) || !strcasecmp( image_name( image ), "epicwebhelper.exe" );
}

/* the memory and places there are; held windows take none (they give theirs) */
static void light_room( struct ps4_light_room *room )
{
    size_t flexible = 0;
    int i;

    if (sceKernelAvailableFlexibleMemorySize( &flexible )) flexible = 0;
    room->flexible = flexible;
    room->total = ps4_vm_direct_total_free();
    room->run = ps4_vm_direct_run();
    room->places = 0;
    pthread_mutex_lock( &locals_lock );
    for (i = 0; i < local_count; i++) room->places += locals[i].local_id >= 0 && !locals[i].held;
    pthread_mutex_unlock( &locals_lock );
}

static int light_hold( void )
{
    const long ended = __atomic_load_n( &window_ended, __ATOMIC_SEQ_CST );
    struct ps4_light_room room;

    light_room( &room );
    return ps4_light_hold( __atomic_load_n( &light_game, __ATOMIC_SEQ_CST ) != 0, ended < 0 ? -1 : now_s() - ended, &room );
}

/* Ends a launcher's window among the 7 (with_held: one that waits there too) and waits until it is gone, 2 s at
 * most: its pid, 0 if there is none. Its launcher starts another, which is held (light_hold). */
static int end_window( const char *why, int with_held )
{
    uint64_t memory = 0, flexible = 0;
    char name[40] = "";
    int i, tries, pid = 0, held = 0, there;

    pthread_mutex_lock( &locals_lock );
    for (i = 0; i < local_count; i++)
    {
        if (locals[i].local_id < 0 || !is_launcher_window( locals[i].image ) || (locals[i].held && !with_held)) continue;
        if (pid && !held) continue;  /* (a whole one first) */
        pid = locals[i].pid;
        held = locals[i].held;
        memory = locals[i].stats.memory;
        flexible = locals[i].stats.flexible;
        snprintf( name, sizeof(name), "%s", image_name( locals[i].image ) );
    }
    pthread_mutex_unlock( &locals_lock );
    if (!pid) return 0;
    __atomic_store_n( &window_ended, now_s(), __ATOMIC_SEQ_CST );
    ps4_local_kill( pid );
    for (tries = 0, there = 1; there && tries < 40; tries++)
    {
        nanosleep( &(struct timespec){ 0, 50000000 }, NULL );
        pthread_mutex_lock( &locals_lock );
        for (i = there = 0; i < local_count; i++) there |= locals[i].pid == pid;
        pthread_mutex_unlock( &locals_lock );
    }
    fprintf( stderr, "wineps4: light mode: %s (process %d, %llu MiB of Wine's memory, %llu MiB flexible%s) ended: %s%s\n", name,
             pid, (unsigned long long)(memory >> 20), (unsigned long long)(flexible >> 20), held ? ", it waited" : "", why,
             there ? " (not gone after 2 s)" : "" );
    return pid;
}

/* before a process starts: room is made for it if it needs some; returns whether it is tried outside the 7 first */
static int light_place( const char *image, int *held )
{
    struct ps4_light_room room;
    enum ps4_light_kind kind = background_program( image ) ? PS4_LIGHT_BACKGROUND : ps4_is_web_helper( image ) ? PS4_LIGHT_WEB :
                               ps4_is_game_image( image ) ? PS4_LIGHT_GAME : PS4_LIGHT_OTHER;

    if (is_launcher_window( image ))
    {
        *held = light_hold();
        if (!*held) __atomic_store_n( &window_ended, -1, __ATOMIC_SEQ_CST );
    }
    light_room( &room );
    if (ps4_light_end_window_first( kind, &room ) && end_window( "its memory is needed for a program that starts", 0 ))
    {
        ps4_shell_notice( "Light mode: the launcher's window made room for a program; it comes back by itself" );
        light_room( &room );
    }
    return ps4_light_outside_first( kind, *held, &room );
}

/* Once a second: the game that runs, whose start ends the launcher's window; and held windows, ended once there is
 * room (their launcher starts one that goes on) or their launcher is gone */
static void *light_thread( void *arg )
{
    (void)arg;
    ps4_thread_register();
    ps4_thread_name( "light mode" );
    for (;;)
    {
        struct { int pid; char name[40]; } games[8];
        int held[8], n = 0, holds = 0, launcher = 0, game = 0, i;
        const int was = light_game, on = light_mode();
        char name[40] = "", text[200];

        nanosleep( &(struct timespec){ 1, 0 }, NULL );
        pthread_mutex_lock( &locals_lock );
        for (i = 0; i < local_count; i++)
        {
            const char *image = image_name( locals[i].image );

            if (locals[i].held && holds < 8) held[holds++] = locals[i].pid;
            launcher |= !strcasecmp( image, "steam.exe" ) || !strcasecmp( image, "epicgameslauncher.exe" );
            if (locals[i].local_id < 0 || n == 8 || !ps4_is_game_image( locals[i].image )) continue;
            if (locals[i].pid != was && now_s() - locals[i].started < PS4_LIGHT_GAME_SECONDS) continue;
            games[n].pid = locals[i].pid;
            snprintf( games[n++].name, sizeof(games[0].name), "%s", image );
        }
        pthread_mutex_unlock( &locals_lock );
        /* (the shell's lock not under locals_lock; one that was a game stays one until it ends) */
        for (i = 0; on && i < n && !game; i++)
            if (games[i].pid == was) game = was;
        for (i = 0; on && i < n && !game; i++)
            if (ps4_shell_presents( games[i].pid )) game = games[i].pid, strcpy( name, games[i].name );
        __atomic_store_n( &light_game, game, __ATOMIC_SEQ_CST );
        if (game && game != was)
        {
            const int ended = end_window( "a game runs", 0 );

            fprintf( stderr, "wineps4: light mode: %s (process %d) is the game\n", name, game );
            if (ended)
            {
                snprintf( text, sizeof(text), "Light mode: the launcher's window is closed while %s runs; it comes back after", name );
                ps4_shell_notice( text );
            }
        }
        else if (was && !game) fprintf( stderr, "wineps4: light mode: no game runs any more\n" );
        if (!holds || (on && launcher && light_hold())) continue;
        for (i = 0; i < holds; i++)
        {
            fprintf( stderr, "wineps4: light mode: the window that waited (process %d) ends: %s\n", held[i],
                     launcher ? "there is room, its launcher starts it again" : "its launcher is gone" );
            ps4_local_kill( held[i] );
        }
        nanosleep( &(struct timespec){ 2, 0 }, NULL );  /* (they are gone from the list by then) */
    }
    return NULL;
}

/* Has the PS4 start argv (argv[0] /app0/wineps4.bin) as a local process with the environment envp,
 * fd0, fd1 and fd2 as its standard input, output and error and server_fd as its wineserver socket
 * (-1: none), or starts it outside the PS4's 7 (Windows' background programs first; any once the 7
 * run): its pid, or -errno; -ENOSYS: the PS4 refuses local processes to the app (the caller forks
 * instead). With ps4_spawn_lock held. */
int ps4_local_spawn( char *const argv[], char *const envp[], int fd0, int fd1, int fd2, int server_fd )
{
    union { struct cmsghdr align; char buf[CMSG_SPACE( 4 * sizeof(int) )]; } control;
    struct spawn_header header = { LOCAL_MAGIC };
    const int send_fds[4] = { fd0, fd1, fd2, server_fd };
    const char *image = argv[1] ? argv[1] : "";
    struct local_msg msg;
    struct msghdr m;
    struct cmsghdr *cmsg;
    struct iovec iov;
    int sock = -1, fds[4], nfds = 0, i, id = -1, pid = -1, ret = -EIO, started, outside_now = 0;
    int held = 0, outside_first;
    char *strings = NULL, *p;

    { void ps4_codeshare_probe_init( void ); ps4_codeshare_probe_init(); }  /* (Settings > Diagnostics > Shared code test) */
    const char *bin;
    size_t size = 0;

    if (__atomic_load_n( &ps4_ending, __ATOMIC_SEQ_CST )) return -ECANCELED;  /* (WinePS4 closes) */
    if (local_state < 0) return -ENOSYS;
    if (app_id < 0 && (app_id = sceSystemServiceGetAppIdOfBigApp()) < 0)
    {
        fprintf( stderr, "wineps4: no app id (0x%08x): programs are forked\n", app_id );
        local_state = -1;
        return -ENOSYS;
    }
    char live[sizeof(live_env) / sizeof(live_env[0])][256];
    const int live_count = live_env_values( live );

    if (light_mode()) outside_first = light_place( image, &held );
    else outside_first = background_program( image ) || ps4_vm_direct_free() < LOW_DIRECT_MEMORY;

    for (i = 0; argv[i]; i++) size += strlen( argv[i] ) + 1;
    header.argc = i;
    for (i = 0; envp[i]; i++)
        if (!skip_env( envp[i] )) size += strlen( envp[i] ) + 1, header.envc++;
    for (i = 0; i < live_count; i++) size += strlen( live[i] ) + 1, header.envc++;
    if (held) size += sizeof(HOLD_ENV), header.envc++;
    header.size = size;
    for (i = 0; i < 4; i++)
        if (send_fds[i] >= 0) fds[nfds++] = send_fds[i], header.fds |= 1 << i;
    if (!(strings = malloc( size ))) return -ENOMEM;
    for (p = strings, i = 0; argv[i]; i++) p = stpcpy( p, argv[i] ) + 1;
    for (i = 0; envp[i]; i++)
        if (!skip_env( envp[i] )) p = stpcpy( p, envp[i] ) + 1;
    for (i = 0; i < live_count; i++) p = stpcpy( p, live[i] ) + 1;
    if (held) p = stpcpy( p, HOLD_ENV ) + 1;

    /* a background program outside the 7 if it can be; else a local process, outside once 7 run */
    /* where it runs: Windows' background programs and helpers outside the PS4's 7 first, and so does any
     * program while the app's direct memory is short (a local process takes its C library's heap and
     * Windows' memory from it, one outside takes the system's pool instead: v00.58's helpers, started
     * with little of it left, took the rest and Steam's web helper died); in light mode ps4_light.h's rule */
    bin = program_image_file( image );
    started = outside_first && start_outside( bin, &sock, &pid );
    if (!started)
    {
        int local = start_local( bin, &sock, &id, &pid );

        /* (v01.62) all 7 taken: a launcher's window gives its place. Steam's Visual C++ setup for Bully ended with
         * nothing installed, as Windows Installer's second process was the 8th (v01.61). */
        if (local == -1 && light_mode() && !is_launcher_window( image ) && end_window( "the PS4's 7 processes are taken", 1 ))
            for (i = 0; i < 10 && (local = start_local( bin, &sock, &id, &pid )) == -1; i++)
                nanosleep( &(struct timespec){ 0, 200000000 }, NULL );
        if (local == -1 && start_outside( bin, &sock, &pid )) started = 1;
        else if (local == 1) started = 1;
        else
        {
            if (local == -1 && !is_launcher_window( image )) ps4_shell_notice( "The PS4 runs 7 Windows processes at once at most: close a program first" );
            ret = local == -2 ? -ENOSYS : local == -1 ? -EAGAIN : -EIO;
            free( strings );
            return ret;
        }
    }

    memset( &m, 0, sizeof(m) );
    iov.iov_base = &header;
    iov.iov_len = sizeof(header);
    m.msg_iov = &iov;
    m.msg_iovlen = 1;
    if (nfds)
    {
        memset( &control, 0, sizeof(control) );
        m.msg_control = control.buf;
        m.msg_controllen = CMSG_SPACE( nfds * sizeof(int) );
        cmsg = CMSG_FIRSTHDR( &m );
        cmsg->cmsg_level = SOL_SOCKET;
        cmsg->cmsg_type = SCM_RIGHTS;
        cmsg->cmsg_len = CMSG_LEN( nfds * sizeof(int) );
        memcpy( CMSG_DATA( cmsg ), fds, nfds * sizeof(int) );
    }
    while (sendmsg( sock, &m, 0 ) == -1)
        if (errno != EINTR) goto failed;
    if (!write_all( sock, strings, size ) || !read_msg( sock, &msg, LOCAL_TIMEOUT_MS ) || msg.magic != MSG_READY)
    {
        fprintf( stderr, "wineps4: %s process %d (pid %d) did not take its hand-off\n", id >= 0 ? "local" : "outside",
                 id, pid );
        goto failed;
    }

    if (id >= 0) local_state = 1;
    pthread_once( &monitor_once, start_monitor );
    pthread_mutex_lock( &locals_lock );
    if (local_count < MAX_PROCS)
    {
        memset( &locals[local_count], 0, sizeof(locals[local_count]) );
        locals[local_count].local_id = id;
        locals[local_count].pid = pid;
        locals[local_count].control = sock;
        locals[local_count].code = -1;
        locals[local_count].held = held;
        locals[local_count].started = now_s();
        snprintf( locals[local_count].image, sizeof(locals[local_count].image), "%s", image );
        local_count++;
        sock = -1;
        outside_now = id < 0 ? outside_count() : 0;
    }
    pthread_mutex_unlock( &locals_lock );
    if (sock != -1) goto failed;  /* (more than this table holds) */
    if (id < 0)  /* (after the lock: see start_outside) */
        fprintf( stderr, "wineps4: %s runs outside the PS4's 7 (process %d, %d outside now)\n", image, pid, outside_now );
    if (held) fprintf( stderr, "wineps4: light mode: %s (process %d) waits\n", image_name( image ), pid );
    ps4_child_started( pid, image );
    if (wake[1] != -1) write( wake[1], "", 1 );
    /* (v01.65: WinePS4 closes meanwhile, and this one isn't among those it ended) */
    if (__atomic_load_n( &ps4_ending, __ATOMIC_SEQ_CST )) end_process( id, pid );
    ret = pid;
    goto done;

failed:
    if (id >= 0) end_process( id, 0 );
    else kill( pid, SIGKILL );
    if (id >= 0 && !local_state)  /* (the first one: the PS4 starts them, but not this way) */
    {
        local_state = -1;
        ret = -ENOSYS;
    }
done:
    if (sock != -1) close( sock );
    free( strings );
    return ret;
}

/* the system's end of every local process (Power > Exit and Restart): their sockets' ends then
 * reach the monitor; how many there were */
int ps4_local_kill_all( void )
{
    int ids[MAX_PROCS], pids[MAX_PROCS], n, i;

    pthread_mutex_lock( &locals_lock );
    for (n = 0; n < local_count; n++) ids[n] = locals[n].local_id, pids[n] = locals[n].pid;
    pthread_mutex_unlock( &locals_lock );
    for (i = 0; i < n; i++) end_process( ids[i], pids[i] );
    return n;
}

/* (v01.65) The desktop has crashed: those the PS4 does not end with the app, at once. No lock: the crash may hold it.
 * (Not outside_pids: its unused places are 0, and kill( 0 ) is the caller's own process group.) */
void ps4_outside_kill_now( void )
{
    int i;

    for (i = 0; i < local_count && i < (int)(sizeof(locals) / sizeof(locals[0])); i++)
        if (locals[i].local_id < 0 && locals[i].pid > 0) kill( locals[i].pid, SIGKILL );
}

/* (v01.64) the ones outside the 7, first of all as WinePS4 closes, by the kernel's hand alone: what they held is the
 * PS4's again, so that a program that waits for memory in the kernel can end. How many were there; 1 s at most. */
int ps4_outside_end_all( void )
{
    int pids[MAX_PROCS], n = 0, i, waited;

    pthread_mutex_lock( &locals_lock );
    for (i = 0; i < local_count; i++) if (locals[i].local_id < 0) pids[n++] = locals[i].pid;
    pthread_mutex_unlock( &locals_lock );
    for (i = 0; i < n; i++) kill( pids[i], SIGKILL );
    for (waited = 0, i = n; i && waited < 100; waited++)
    {
        nanosleep( &(struct timespec){ 0, 10000000 }, NULL );
        pthread_mutex_lock( &locals_lock );
        i = outside_count();
        pthread_mutex_unlock( &locals_lock );
    }
    return n;
}

/* Task Manager's list (shell.h): the local processes and the ones outside the 7, with their
 * programs and last figures */
int ps4_process_list( struct ps4_process_info *list, int max )
{
    int i, n = 0;

    pthread_mutex_lock( &locals_lock );
    for (i = 0; i < local_count && n < max; i++, n++)
    {
        list[n].pid = locals[i].pid;
        snprintf( list[n].image, sizeof(list[n].image), "%s", locals[i].image );
        list[n].cpu_seconds = locals[i].stats.cpu_us / 1e6;
        list[n].memory = locals[i].stats.memory;
        list[n].flexible = locals[i].stats.flexible;
        list[n].shared = locals[i].stats.shared;
        list[n].outside = locals[i].local_id < 0;
        list[n].controller = (locals[i].stats.flags & STATS_CONTROLLER) != 0;
    }
    pthread_mutex_unlock( &locals_lock );
    return n;
}

/* the Performance log's figure (shell.h), read without the lock */
unsigned long long ps4_outside_pool( void )
{
    return __atomic_load_n( &outside_pool, __ATOMIC_RELAXED );
}

/* one of them (a stuck wineboot; Task Manager's End task) */
void ps4_local_kill( int pid )
{
    int i, id = -1;

    pthread_mutex_lock( &locals_lock );
    for (i = 0; i < local_count; i++)
        if (locals[i].pid == pid) id = locals[i].local_id;
    pthread_mutex_unlock( &locals_lock );
    end_process( id, pid );
}

/* Is pid one of the app's local processes (among the PS4's 7, not outside)? wineserver's sections in
 * direct memory are theirs only (port/ps4_wine_vm.c) */
int ps4_pid_local( int pid )
{
    int i, local = 0;

    pthread_mutex_lock( &locals_lock );
    for (i = 0; i < local_count; i++)
        if (locals[i].pid == pid) local = locals[i].local_id >= 0;
    pthread_mutex_unlock( &locals_lock );
    return local;
}

/* The memory guard (Settings > Diagnostics > Memory guard; WINEPS4_MEMORY_GUARD=0: off). The local
 * processes all take the app's flexible memory, about 1 GiB between them, and the PS4 doesn't refuse
 * a page when it is gone: the thread that touched it waits in the kernel for good, and the app's
 * processes stood one after another (v00.63 to v00.65, each time as a game started from Steam, whose
 * web helper held 465 MiB of it). Four times a second the desktop reads what is free: under
 * GUARD_WARN it tells who holds it, under GUARD_LOW it ends the web helper (a launcher's browser,
 * which the launcher starts again) that holds the most, once in GUARD_PAUSE seconds. Without printf
 * or the desktop's locks: it runs when anything else may stand. */
#define GUARD_WARN  (192ull << 20)
#define GUARD_LOW   PS4_LIGHT_GUARD        /* (a launcher's window; the others: PS4_LIGHT_GUARD_OTHER) */
#define GUARD_PAUSE 30
extern void (*ps4_kstate_log)( const char *line );

static const char *const web_helpers[] =
{
    "steamwebhelper.exe", "epicwebhelper.exe", "qtwebengineprocess.exe", "msedgewebview2.exe",
    "cefsharp.browsersubprocess.exe", NULL
};

static const char *image_name( const char *image )
{
    const char *name = image, *p;

    for (p = image; *p; p++)
        if (*p == '\\' || *p == '/') name = p + 1;
    return name;
}

/* (the memory guard's, and the priority a program process takes: port/ps4_main.c) */
int ps4_is_web_helper( const char *image )
{
    int i;

    for (i = 0; web_helpers[i]; i++)
        if (!strcasecmp( image_name( image ), web_helpers[i] )) return 1;
    return 0;
}

/* (v01.27) Whether a program is a game, for a launcher's web helper that waits while one runs (Wine's
 * dlls/ntdll/unix/server.c, ps4_web_helper_wait): any program but Windows' own and its tools, launchers and
 * their web helpers, and installers, updaters and crash reporters (by their names: a game's DirectX setup
 * isn't one). */
int ps4_is_game_image( const char *image )
{
    static const char *const others[] =
    {
        "winedbg.exe", "start.exe", "notepad.exe", "winecfg.exe", "regedit.exe", "taskmgr.exe", "control.exe",
        "iexplore.exe", "wordpad.exe", "winefile.exe", "winemine.exe", "steamsysinfo.exe", "gameoverlayui.exe",
        "gameoverlayui64.exe", "epiconlineservicesuihelper.exe", "epiconlineserviceshost.exe", NULL
    };
    static const char *const words[] = { "setup", "install", "unins", "redist", "update", "crash", "report", NULL };
    const char *name = image_name( image );
    char lower[64];
    size_t n;
    int i;

    if (!*name || background_program( image ) || ps4_is_web_helper( image )) return 0;
    for (i = 0; lite_programs[i]; i++)
        if (!strcasecmp( name, lite_programs[i] )) return 0;
    for (i = 0; others[i]; i++)
        if (!strcasecmp( name, others[i] )) return 0;
    for (n = 0; name[n] && n < sizeof(lower) - 1; n++)
        lower[n] = name[n] >= 'A' && name[n] <= 'Z' ? name[n] + 32 : name[n];
    lower[n] = 0;
    for (i = 0; words[i]; i++)
        if (strstr( lower, words[i] )) return 0;
    return 1;
}

/* (v01.58) Whether a program is open, for the updates' download, which waits meanwhile (shell/desktop.cpp's
 * updates_step; C:\windows is left out there): any, launchers and installers too, whatever its name says, but
 * what stays behind with nothing open (services, crash handlers, updaters). */
int ps4_is_open_program( const char *image )
{
    static const char *const behind[] =
    {
        "explorer.exe", "wineboot.exe", "start.exe", "winedbg.exe", "epiconlineservicesuihelper.exe",
        "epiconlineserviceshost.exe", NULL
    };
    const char *name = image_name( image );
    int i;

    if (!*name || background_program( image )) return 0;
    for (i = 0; behind[i]; i++)
        if (!strcasecmp( name, behind[i] )) return 0;
    return 1;
}

static void guard_log( struct ps4_line *l )
{
    l->text[l->len] = 0;
    if (ps4_kstate_log) ps4_kstate_log( l->text );
}

/* who holds the app's flexible memory: its four largest local processes */
static void guard_holders( struct ps4_line *l )
{
    struct { int pid; uint64_t flexible, shared; char name[40]; } top[4] = { { 0 } };
    int i, j, n = 0;

    pthread_mutex_lock( &locals_lock );
    for (i = 0; i < local_count; i++)
    {
        const uint64_t size = locals[i].stats.flexible + locals[i].stats.shared;

        if (locals[i].local_id < 0) continue;  /* (outside the 7: the system's memory) */
        for (j = n < 4 ? n : 4; j > 0 && top[j - 1].flexible + top[j - 1].shared < size; j--)
            if (j < 4) top[j] = top[j - 1];
        if (j >= 4) continue;
        top[j].pid = locals[i].pid;
        top[j].flexible = locals[i].stats.flexible;
        top[j].shared = locals[i].stats.shared;
        snprintf( top[j].name, sizeof(top[j].name), "%s", image_name( locals[i].image ) );
        if (n < 4) n++;
    }
    pthread_mutex_unlock( &locals_lock );
    for (i = 0; i < n; i++)
    {
        ps4_line_str( l, i ? ", " : " (" );
        ps4_line_str( l, top[i].name );
        ps4_line_str( l, " " );
        ps4_line_num( l, (long long)(top[i].flexible >> 20) );
        ps4_line_str( l, " MiB flexible and " );
        ps4_line_num( l, (long long)(top[i].shared >> 20) );
        ps4_line_str( l, " MiB shared" );
    }
    if (n) ps4_line_str( l, ")" );
}

/* Direct memory too, once a second (v00.72): programs' Windows memory comes from it in 64 MiB chunks, and a
 * chunk is refused once all of it free is under the app's 256 MiB plus one; the program's allocation then
 * fails (Steam: "OUT OF MEMORY! attempted allocation size: 1035871", its fatal assert, and its service and web
 * helper with it, 75 s after Iron Snout closed). Under GUARD_DIRECT_LOW the web helper holding the most
 * (Wine's memory, by its last figures) ends, once in GUARD_PAUSE seconds: its launcher starts it again. */
#define GUARD_DIRECT_LOW ((256ull + 256) << 20)
/* (v01.27) a web helper holding less is not ended: one that waits while a game runs (Wine's ntdll/unix/server.c,
 * ps4_web_helper_wait) holds 30-50 MiB, and ending it would only have its launcher start it again */
#define GUARD_VICTIM_MIN_MEMORY   (128ull << 20)
#define GUARD_VICTIM_MIN_FLEXIBLE (96ull << 20)
extern unsigned long long ps4_vm_direct_total_free( void );

static void direct_guard( time_t *last_end )
{
    const unsigned long long free_all = ps4_vm_direct_total_free();
    uint64_t most = 0;
    char name[40] = "";
    struct ps4_line l;
    struct timespec now;
    int i, victim = -1;

    if (free_all >= GUARD_DIRECT_LOW) return;
    clock_gettime( CLOCK_MONOTONIC, &now );
    if (*last_end && now.tv_sec - *last_end < GUARD_PAUSE) return;
    pthread_mutex_lock( &locals_lock );
    for (i = 0; i < local_count; i++)
    {
        if (locals[i].local_id < 0 || !ps4_is_web_helper( locals[i].image ) || locals[i].stats.memory < most ||
            locals[i].stats.memory < GUARD_VICTIM_MIN_MEMORY) continue;
        most = locals[i].stats.memory;
        victim = locals[i].pid;
        snprintf( name, sizeof(name), "%s", image_name( locals[i].image ) );
    }
    pthread_mutex_unlock( &locals_lock );
    *last_end = now.tv_sec;
    l.len = 0;
    ps4_line_str( &l, "wineps4: memory guard: " );
    ps4_line_num( &l, (long long)(free_all >> 20) );
    ps4_line_str( &l, " MiB of the app's direct memory free" );
    if (victim < 0)
    {
        ps4_line_str( &l, ", and no web helper to end: programs' next allocations may fail" );
        guard_log( &l );
        return;
    }
    __atomic_store_n( &window_ended, (long)now.tv_sec, __ATOMIC_SEQ_CST );  /* (light mode: the next one waits for room) */
    ps4_local_kill( victim );
    ps4_line_str( &l, ": " );
    ps4_line_str( &l, name );
    ps4_line_str( &l, " (process " );
    ps4_line_num( &l, victim );
    ps4_line_str( &l, ", " );
    ps4_line_num( &l, (long long)(most >> 20) );
    ps4_line_str( &l, " MiB of Wine's memory) ended, its launcher starts it again" );
    guard_log( &l );
    ps4_shell_notice( "Memory for programs was nearly used up: the launcher's window was restarted to free it" );
}

static void *memory_guard( void *arg )
{
    const struct timespec tick = { 0, 250000000 };
    time_t last_end = 0;
    unsigned int direct_tick = 0;
    int warned = 0;
    sigset_t set;

    sigfillset( &set );
    pthread_sigmask( SIG_BLOCK, &set, NULL );
    ps4_thread_name( "memory guard" );
    ps4_touch_stack( 32 << 10 );  /* (pages first touched when memory is gone: a fault that stands) */
    for (;;)
    {
        size_t free_size = 0;
        uint64_t most = 0;
        int i, victim = -1;
        char name[40] = "";
        struct ps4_line l;
        struct timespec now;

        nanosleep( &tick, NULL );
        if (!(++direct_tick % 4)) direct_guard( &last_end );
        if (sceKernelAvailableFlexibleMemorySize( &free_size )) continue;
        if (free_size >= GUARD_WARN)
        {
            warned = 0;
            continue;
        }
        if (!warned)
        {
            warned = 1;
            l.len = 0;
            ps4_line_str( &l, "wineps4: memory guard: the app's flexible memory is down to " );
            ps4_line_num( &l, (long long)(free_size >> 20) );
            ps4_line_str( &l, " MiB free" );
            guard_holders( &l );
            guard_log( &l );
        }
        if (free_size >= GUARD_LOW) continue;
        clock_gettime( CLOCK_MONOTONIC, &now );
        if (last_end && now.tv_sec - last_end < GUARD_PAUSE) continue;
        pthread_mutex_lock( &locals_lock );
        for (i = 0; i < local_count; i++)
        {
            const uint64_t size = locals[i].stats.flexible + locals[i].stats.shared;

            if (locals[i].local_id < 0 || !ps4_is_web_helper( locals[i].image ) || size < most ||
                size < GUARD_VICTIM_MIN_FLEXIBLE) continue;
            if (!ps4_light_guard_ends( light_mode() && is_launcher_window( locals[i].image ), free_size )) continue;
            most = size;
            victim = locals[i].pid;
            snprintf( name, sizeof(name), "%s", image_name( locals[i].image ) );
        }
        pthread_mutex_unlock( &locals_lock );
        if (victim < 0 && !ps4_light_guard_ends( 0, free_size )) continue;
        l.len = 0;
        ps4_line_str( &l, "wineps4: memory guard: " );
        ps4_line_num( &l, (long long)(free_size >> 20) );
        ps4_line_str( &l, " MiB of the app's flexible memory free" );
        if (victim < 0)
        {
            ps4_line_str( &l, ", and no web helper to end: the app may stand" );
            guard_holders( &l );
            guard_log( &l );
            last_end = now.tv_sec;  /* (told once a pause) */
            continue;
        }
        last_end = now.tv_sec;
        __atomic_store_n( &window_ended, (long)now.tv_sec, __ATOMIC_SEQ_CST );
        ps4_local_kill( victim );  /* (first: the notice takes the desktop's lock) */
        ps4_line_str( &l, ": " );
        ps4_line_str( &l, name );
        ps4_line_str( &l, " (process " );
        ps4_line_num( &l, victim );
        ps4_line_str( &l, ", " );
        ps4_line_num( &l, (long long)(most >> 20) );
        ps4_line_str( &l, " MiB of it) ended, its launcher starts it again" );
        guard_log( &l );
        ps4_shell_notice( "Memory for programs was nearly used up: the launcher's window was restarted to free it" );
    }
    return NULL;
}

void ps4_memory_guard_start( void )
{
    const char *setting = getenv( "WINEPS4_MEMORY_GUARD" );
    pthread_t thread;

    if (!pthread_create( &thread, NULL, light_thread, NULL )) pthread_detach( thread );
    if (!pthread_create( &thread, NULL, pool_guard, NULL )) pthread_detach( thread );
    pthread_once( &enders_once, start_enders );
    if (setting && !strcmp( setting, "0" )) return;
    if (!pthread_create( &thread, NULL, memory_guard, NULL )) pthread_detach( thread );
}

/* the end of the desktop: the local process ends at once */
static void *desktop_watch( void *arg )
{
    char c;

    while (read( (int)(long)arg, &c, 1 ) == -1 && errno == EINTR) ;
    ps4_process_exit_now( 1 );
}

extern unsigned long long ps4_vm_backed_bytes( void );
extern volatile int ps4_controller_opened;  /* (ps4_wine_port.c) */
extern void ps4_heartbeat_check( void );
extern int ps4_memory_census( uint64_t *flexible, uint64_t *shared );
extern void ps4_memory_breakdown( const char *who );

/* a local process's program (its file name), for its own lines */
static char program_name[64] = "a program";

/* Outside the PS4's 7 (v00.77): what this process holds of the pool those share, into wine.log at 0 s
 * (the hand-off done, Wine not started: the process's own cost), 15 s (with what its mappings are) and
 * 60 s: would Windows' background programs in one process give the pool back? (Settings > Diagnostics >
 * Performance log: WINEPS4_PERF_LOG=0 off) */
static void outside_memory_line( unsigned int seconds, uint64_t flexible, uint64_t shared )
{
    size_t pool = 0;

    if (sceKernelAvailableFlexibleMemorySize( &pool )) pool = 0;
    fprintf( stderr, "wineps4: memory outside the 7: %s after %u s: its own mappings %llu KiB flexible and %llu KiB "
             "shared, Wine's memory %llu KiB backed; the pool %llu KiB free\n", program_name, seconds,
             (unsigned long long)(flexible >> 10), (unsigned long long)(shared >> 10),
             (unsigned long long)(ps4_vm_backed_bytes() >> 10), (unsigned long long)(pool >> 10) );
    if (seconds == 15) ps4_memory_breakdown( program_name );
}

/* the process's figures for the desktop's Task Manager, every second (one write each: they don't
 * mix with the exit code's), its mappings every 5 s, what they are once a minute while they are many
 * (BREAKDOWN_FLEXIBLE); and whether the desktop still beats (port/ps4_kstate.c: before the write,
 * which a desktop that stands stops reading) */
#define BREAKDOWN_FLEXIBLE (192ull << 20)
void ps4_code_profile_start( const char *program );
static void *stats_thread( void *arg )
{
    const int sock = (int)(long)arg;
    uint64_t flexible = 0, shared = 0;
    unsigned int tick = 0, last_breakdown = 0;
    const char *perf_log = getenv( "WINEPS4_PERF_LOG" );
    const int outside_lines = ps4_outside_process && (!perf_log || strcmp( perf_log, "0" ));
    sigset_t all;

    sigfillset( &all );
    pthread_sigmask( SIG_BLOCK, &all, NULL );  /* (Wine's signals are its own threads') */
    ps4_thread_name( "stats" );
    for (;;)
    {
        struct { struct local_msg msg; struct local_stats stats; } m = { { MSG_STATS, 0 } };
        struct rusage usage;

        ps4_heartbeat_check();
        if (!(tick++ % 5)) ps4_memory_census( &flexible, &shared );
        if (outside_lines && (tick == 1 || tick == 16 || tick == 61))  /* (the census just taken) */
            outside_memory_line( tick - 1, flexible, shared );
        if (flexible >= BREAKDOWN_FLEXIBLE && (!last_breakdown || tick - last_breakdown >= 60))
        {
            last_breakdown = tick;
            ps4_memory_breakdown( program_name );
        }
        m.stats.flexible = flexible;
        m.stats.shared = shared;
        if (!getrusage( RUSAGE_SELF, &usage ))
            m.stats.cpu_us = (uint64_t)(usage.ru_utime.tv_sec + usage.ru_stime.tv_sec) * 1000000 +
                             usage.ru_utime.tv_usec + usage.ru_stime.tv_usec;
        m.stats.memory = ps4_vm_backed_bytes();
        if (ps4_controller_opened) m.stats.flags |= STATS_CONTROLLER;
        if (ps4_outside_process)
        {
            size_t pool = 0;
            if (!sceKernelAvailableFlexibleMemorySize( &pool )) m.stats.pool = pool ? pool : 1;
        }
        if (!write_all( sock, &m, sizeof(m) )) break;
        sleep( 1 );
    }
    return NULL;
}

/* Is this a local process (argv has LOCAL_ARG: 1) or one the desktop started outside the PS4's 7
 * (OUTSIDE_ARG: 2)? */
int ps4_local_child( int argc, char **argv )
{
    int i;

    for (i = 0; i < argc; i++)
    {
        if (argv[i] && !strcmp( argv[i], LOCAL_ARG )) return 1;
        if (argv[i] && !strcmp( argv[i], OUTSIDE_ARG )) return 2;
    }
    return 0;
}

/* A local process: the desktop's hand-off over the system's socket (outside the 7: its descriptor
 * 3). Sets the environment and the standard descriptors and returns the program's arguments; 0: no
 * hand-off. */
int ps4_local_child_setup( int outside, int *argc_out, char ***argv_out )
{
    union { struct cmsghdr align; char buf[CMSG_SPACE( 4 * sizeof(int) )]; } control;
    struct spawn_header header;
    struct local_msg msg = { MSG_HELLO, (int32_t)getpid() };
    struct msghdr m;
    struct cmsghdr *cmsg;
    struct iovec iov;
    pthread_attr_t attr;
    pthread_t thread;
    int sock = outside ? 3 : sceSystemServiceGetParentSocket(), got[4], ngot = 0, fds[4] = { -1, -1, -1, -1 }, i, k;
    char **list, *strings, *p, *end, number[16];
    ssize_t n;

    if (sock < 0 || fcntl( sock, F_GETFD ) == -1) sock = 3;  /* (where the system puts it) */
    if (fcntl( sock, F_GETFD ) == -1 || !write_all( sock, &msg, sizeof(msg) )) return 0;

    memset( &m, 0, sizeof(m) );
    iov.iov_base = &header;
    iov.iov_len = sizeof(header);
    m.msg_iov = &iov;
    m.msg_iovlen = 1;
    m.msg_control = control.buf;
    m.msg_controllen = sizeof(control.buf);
    while ((n = recvmsg( sock, &m, MSG_WAITALL )) == -1 && errno == EINTR) ;
    for (cmsg = CMSG_FIRSTHDR( &m ); n > 0 && cmsg; cmsg = CMSG_NXTHDR( &m, cmsg ))
        if (cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_RIGHTS)
            for (k = 0; k < (int)((cmsg->cmsg_len - CMSG_LEN( 0 )) / sizeof(int)) && ngot < 4; k++)
                memcpy( &got[ngot++], CMSG_DATA( cmsg ) + k * sizeof(int), sizeof(int) );
    if (n != sizeof(header) || header.magic != LOCAL_MAGIC || !header.argc || header.size > SPAWN_MAX ||
        header.argc + header.envc > SPAWN_MAX / 2)
        return 0;
    for (i = k = 0; i < 4; i++)
        if ((header.fds & (1 << i)) && k < ngot) fds[i] = got[k++];

    /* out of the way first (a fresh descriptor table: what came may sit at 0, 1 or 2), then in place */
    for (i = 0; i < 4; i++)
        if (fds[i] >= 0)
        {
            const int high = fcntl( fds[i], F_DUPFD, 20 );
            close( fds[i] );
            fds[i] = high;
        }
    for (i = 0; i < 3; i++)
    {
        if (fds[i] >= 0)
        {
            dup2( fds[i], i );
            close( fds[i] );
        }
        else if (fcntl( i, F_GETFD ) == -1)
        {
            const int null = open( "/dev/null", O_RDWR );
            if (null >= 0 && null != i)
            {
                dup2( null, i );
                close( null );
            }
        }
    }

    if (!(strings = malloc( header.size + 1 )) || !(list = calloc( header.argc + 1, sizeof(*list) ))) return 0;
    if (!read_all( sock, strings, header.size )) return 0;
    strings[header.size] = 0;
    for (p = strings, end = strings + header.size, i = 0; i < (int)(header.argc + header.envc); i++)
    {
        if (p >= end) return 0;
        if (i < (int)header.argc) list[i] = p;
        else putenv( p );  /* (kept: strings stays) */
        p += strlen( p ) + 1;
    }
    unsetenv( "WINEPS4_LIFELINE" );
    if (fds[3] >= 0)
    {
        snprintf( number, sizeof(number), "%d", fds[3] );
        setenv( "WINESERVERSOCKET", number, 1 );
    }

    msg.magic = MSG_READY;
    msg.value = 0;
    if (!write_all( sock, &msg, sizeof(msg) )) return 0;
    fcntl( sock, F_SETFD, FD_CLOEXEC );
    ps4_control_fd = sock;
    if (!outside) ps4_section_probe();  /* (may wineserver's sections be in direct memory?) */
    snprintf( program_name, sizeof(program_name), "%s", image_name( header.argc > 1 ? list[1] : list[0] ) );
    {
        char who[96];
        void ps4_codeshare_probe( const char *who );  /* (port/ps4_wine_port.c: Settings > Diagnostics > Shared code test) */
        snprintf( who, sizeof(who), "%s (%s)", program_name, outside ? "outside the 7" : "one of the 7" );
        ps4_codeshare_probe( who );
        { void ps4_call_probe( const char *who ); ps4_call_probe( who ); }  /* (its cores; Settings > Diagnostics > 32-bit call test) */
    }
    pthread_attr_init( &attr );
    pthread_attr_setstacksize( &attr, 64 << 10 );
    if (!pthread_create( &thread, &attr, desktop_watch, (void *)(long)sock )) pthread_detach( thread );
    if (!pthread_create( &thread, &attr, stats_thread, (void *)(long)sock )) pthread_detach( thread );
    pthread_attr_destroy( &attr );
    if (!outside) ps4_code_profile_start( program_name );  /* (Settings > Diagnostics > Code profile) */
    *argc_out = header.argc;
    *argv_out = list;
    return 1;
}

/* --- A program's side -------------------------------------------------------------------------- */

/* Has the desktop start path (argv[0] is path), with fd0/fd1 as its standard input/output and
 * server_fd kept at its number (the environment's WINESERVERSOCKET): its pid, or -1. When the desktop
 * can't be reached, the program starts it itself (ps4_spawn). */
pid_t ps4_spawn_program( const char *path, char **argv, char **envp, int fd0, int fd1, int server_fd )
{
    static int no_desktop;
    struct spawn_header header = { SPAWN_MAGIC };
    struct sockaddr_un addr;
    union { struct cmsghdr align; char buf[CMSG_SPACE( 3 * sizeof(int) )]; } control;
    struct msghdr msg;
    struct cmsghdr *cmsg;
    struct iovec iov;
    int fds[3], nfds = 0, sock, i, answer;
    char *strings, *p;
    size_t size = strlen( path ) + 1;

    for (i = 0; argv[i]; i++) size += strlen( argv[i] ) + 1;
    header.argc = i + 1;
    for (i = 0; envp[i]; i++) size += strlen( envp[i] ) + 1;
    header.envc = i;
    header.size = size;
    if (fd0 >= 0) { fds[nfds++] = fd0; header.fds |= 1; }
    if (fd1 >= 0) { fds[nfds++] = fd1; header.fds |= 2; }
    if (server_fd >= 0) { fds[nfds++] = server_fd; header.fds |= 4; }

    if (no_desktop || size > SPAWN_MAX || (sock = socket( AF_UNIX, SOCK_STREAM, 0 )) == -1)
        return ps4_spawn( path, argv, envp, fd0, fd1 );
    fcntl( sock, F_SETFD, FD_CLOEXEC );
    socket_address( &addr );
    if (connect( sock, (struct sockaddr *)&addr, sizeof(addr) ) == -1)
    {
        fprintf( stderr, "wineps4: process %d: the desktop does not start processes (%s): started here\n",
                 (int)getpid(), strerror( errno ) );
        close( sock );
        no_desktop = 1;
        return ps4_spawn( path, argv, envp, fd0, fd1 );
    }

    if (!(strings = malloc( size )))
    {
        close( sock );
        errno = ENOMEM;
        return -1;
    }
    p = strings;
    p = stpcpy( p, path ) + 1;
    for (i = 0; argv[i]; i++) p = stpcpy( p, argv[i] ) + 1;
    for (i = 0; envp[i]; i++) p = stpcpy( p, envp[i] ) + 1;

    memset( &msg, 0, sizeof(msg) );
    iov.iov_base = &header;
    iov.iov_len = sizeof(header);
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    if (nfds)
    {
        memset( &control, 0, sizeof(control) );
        msg.msg_control = control.buf;
        msg.msg_controllen = CMSG_SPACE( nfds * sizeof(int) );
        cmsg = CMSG_FIRSTHDR( &msg );
        cmsg->cmsg_level = SOL_SOCKET;
        cmsg->cmsg_type = SCM_RIGHTS;
        cmsg->cmsg_len = CMSG_LEN( nfds * sizeof(int) );
        memcpy( CMSG_DATA( cmsg ), fds, nfds * sizeof(int) );
    }
    answer = -EPIPE;
    while (sendmsg( sock, &msg, 0 ) == -1)
        if (errno != EINTR) goto done;
    if (!write_all( sock, strings, size ) || !read_all( sock, &answer, sizeof(answer) )) answer = -EPIPE;
done:
    free( strings );
    close( sock );
    if (answer < 0)
    {
        errno = -answer;
        return -1;
    }
    return answer;
}

/* --- The desktop's side ------------------------------------------------------------------------ */

/* one request on conn: the process started, or -errno */
static int serve( int conn )
{
    struct spawn_header header;
    union { struct cmsghdr align; char buf[CMSG_SPACE( 3 * sizeof(int) )]; } control;
    struct msghdr msg;
    struct cmsghdr *cmsg;
    struct iovec iov;
    int fds[3] = { -1, -1, -1 }, got[3], ngot = 0, i, k, fd0 = -1, fd1 = -1, server = -1, ret;
    char **list = NULL, *strings = NULL, *p, *end, server_env[40];
    ssize_t n;

    memset( &msg, 0, sizeof(msg) );
    iov.iov_base = &header;
    iov.iov_len = sizeof(header);
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = control.buf;
    msg.msg_controllen = sizeof(control.buf);
    while ((n = recvmsg( conn, &msg, MSG_WAITALL )) == -1 && errno == EINTR) ;
    for (cmsg = CMSG_FIRSTHDR( &msg ); n > 0 && cmsg; cmsg = CMSG_NXTHDR( &msg, cmsg ))
        if (cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_RIGHTS)
            for (k = 0; k < (int)((cmsg->cmsg_len - CMSG_LEN( 0 )) / sizeof(int)) && ngot < 3; k++)
                memcpy( &got[ngot++], CMSG_DATA( cmsg ) + k * sizeof(int), sizeof(int) );
    ret = -EPROTO;
    if (n != sizeof(header) || header.magic != SPAWN_MAGIC || header.argc < 2 || header.size > SPAWN_MAX ||
        header.argc + header.envc > SPAWN_MAX / 2)
        goto done;
    for (i = k = 0; i < 3; i++)
        if ((header.fds & (1 << i)) && k < ngot) fds[i] = got[k++];
    fd0 = fds[0];
    fd1 = fds[1];
    server = fds[2];
    if (fd0 >= 0) fcntl( fd0, F_SETFD, FD_CLOEXEC );  /* (the child gets them as 0 and 1) */
    if (fd1 >= 0) fcntl( fd1, F_SETFD, FD_CLOEXEC );

    ret = -ENOMEM;
    if (!(strings = malloc( header.size + 1 )) || !(list = calloc( header.argc + header.envc + 2, sizeof(*list) )))
        goto done;
    ret = -EPROTO;
    if (!read_all( conn, strings, header.size )) goto done;
    strings[header.size] = 0;
    /* path, args, NULL, environment, NULL */
    for (p = strings, end = strings + header.size, i = 0; i < (int)(header.argc + header.envc); i++)
    {
        if (p >= end) goto done;
        list[i < (int)header.argc ? i : i + 1] = p;
        p += strlen( p ) + 1;
    }
    /* a local process (its standard error is the desktop's: wine.log), else forked */
    if ((ret = ps4_local_spawn( list + 1, list + header.argc + 1, fd0, fd1, 2, server )) != -ENOSYS) goto done;
    if (server >= 0)  /* the socket is at another number here */
        for (i = header.argc + 1; list[i]; i++)
            if (!strncmp( list[i], "WINESERVERSOCKET=", 17 ))
            {
                snprintf( server_env, sizeof(server_env), "WINESERVERSOCKET=%d", server );
                list[i] = server_env;
            }
    ret = ps4_spawn( list[0], list + 1, list + header.argc + 1, fd0, fd1 );
    if (ret == -1) ret = -errno;
    else ps4_child_started( ret, header.argc > 2 ? list[2] : list[0] );

done:
    for (i = 0; i < ngot; i++) close( got[i] );
    free( list );
    free( strings );
    return ret;
}

static void *broker_thread( void *arg )
{
    const int listener = (int)(long)arg;

    ps4_thread_register();  /* (the freeze report's) */
    ps4_thread_name( "spawn broker" );
    for (;;)
    {
        int conn = accept( listener, NULL, NULL ), answer;

        if (conn == -1)
        {
            if (errno != EINTR && errno != ECONNABORTED) usleep( 100000 );
            continue;
        }
        fcntl( conn, F_SETFD, FD_CLOEXEC );
        pthread_mutex_lock( &ps4_spawn_lock );
        answer = serve( conn );
        pthread_mutex_unlock( &ps4_spawn_lock );
        if (answer < 0) fprintf( stderr, "wineps4: desktop: a process did not start: %s\n", strerror( -answer ) );
        write_all( conn, &answer, sizeof(answer) );
        close( conn );
    }
    return NULL;
}

/* the desktop: starts taking the programs' requests */
int ps4_spawn_broker_start( void )
{
    struct sockaddr_un addr;
    pthread_t thread;
    int listener = socket( AF_UNIX, SOCK_STREAM, 0 );

    if (listener == -1) return 0;
    fcntl( listener, F_SETFD, FD_CLOEXEC );
    socket_address( &addr );
    unlink( SPAWN_SOCKET );
    if (bind( listener, (struct sockaddr *)&addr, sizeof(addr) ) == -1 || listen( listener, 32 ) == -1 ||
        pthread_create( &thread, NULL, broker_thread, (void *)(long)listener ))
    {
        fprintf( stderr, "wineps4: desktop: %s: %s\n", SPAWN_SOCKET, strerror( errno ) );
        close( listener );
        return 0;
    }
    pthread_detach( thread );
    return 1;
}
