/* The frame rate report inside a PC's Wine (tests only): what the PS4's kernel and ps4-kit give it there, from Linux.
 * Linked into a test build's ntdll.so with ps4_framereport.c and ps4_codeprof.c, all with -DPS4_FRAME_REPORT_PC, ntdll's Unix
 * side too; win32u's vkQueuePresentKHR calls ps4_pc_present (weak). WINEPS4_FRAME_REPORT=1 as on the PS4. */
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/prctl.h>
#include "../port/include/ps4_framereport.h"
#include "ps4_kit_diag.h"

int ps4_raw_sigaction( int sig, const struct sigaction *act, struct sigaction *old ) { return sigaction( sig, act, old ); }
void ps4_thread_name( const char *name ) { prctl( PR_SET_NAME, name ); }
void ps4_kit_name_thread( const char *name ) { prctl( PR_SET_NAME, name ); }
int ps4_kstate_init( const char *name ) { prctl( PR_SET_NAME, name ); return 0; }
const char *ps4_kstate_calibration( void ) { return "/proc"; }
int ps4_guard_set_look( void (*look)( const ps4_kstate_thread_t *, int, unsigned long long ) ) { (void)look; return -1; }

static int slurp( const char *path, char *buffer, int size )
{
    const int fd = open( path, O_RDONLY );
    int n = fd < 0 ? -1 : (int)read( fd, buffer, size - 1 );
    if (fd >= 0) close( fd );
    buffer[n > 0 ? n : 0] = 0;
    return n;
}

int ps4_kstate_read( ps4_kstate_thread_t *out, int max )
{
    DIR *dir = opendir( "/proc/self/task" );
    struct dirent *e;
    int n = 0;

    if (!dir) return -1;
    while ((e = readdir( dir )) && n < max)
    {
        ps4_kstate_thread_t *t = &out[n];
        char path[96], text[512], *p;
        unsigned long long run = 0;

        if (e->d_name[0] == '.') continue;
        memset( t, 0, sizeof(*t) );
        t->tid = atoi( e->d_name );
        snprintf( path, sizeof(path), "/proc/self/task/%d/schedstat", t->tid );
        if (slurp( path, text, sizeof(text) ) <= 0) continue;
        sscanf( text, "%llu", &run );
        t->runtime_us = run / 1000;
        snprintf( path, sizeof(path), "/proc/self/task/%d/stat", t->tid );
        if (slurp( path, text, sizeof(text) ) <= 0 || !(p = strrchr( text, ')' ))) continue;
        *p = 0;
        snprintf( t->name, sizeof(t->name), "%s", strchr( text, '(' ) + 1 );
        t->stat = p[2] == 'R' ? 2 : 3;
        t->oncpu = 0;  /* (ready and running look the same here) */
        snprintf( path, sizeof(path), "/proc/self/task/%d/wchan", t->tid );
        if (t->stat == 3 && slurp( path, text, sizeof(text) ) > 0) snprintf( t->wmesg, sizeof(t->wmesg), "%.8s", text );
        n++;
    }
    closedir( dir );
    return n;
}

__attribute__((visibility("default"))) void ps4_pc_present( void )
{
    static int started;

    if (!__atomic_exchange_n( &started, 1, __ATOMIC_ACQ_REL ))
    {
        char line[1024], *exe = NULL;
        int n = slurp( "/proc/self/cmdline", line, sizeof(line) ), i;

        for (i = 0; i < n; i += strlen( line + i ) + 1) if (strstr( line + i, ".exe" )) { exe = line + i; break; }
        ps4_frame_report_start( exe ? exe : "program.exe" );
    }
    ps4_frame_presented();
}
