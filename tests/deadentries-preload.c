/* For tests/deadentries.sh: gives Wine on Linux the dead records the PS4's file system (UFS) leaves in a folder. A file deleted from a
 * folder named in $DEAD_ENTRIES_IN (a part of its path) shows in it from then on with inode 0, as UFS has it where the file
 * was the first of its 512 bytes, and as the PS4's toolchain's readdir hands it on. $DEAD_ENTRIES_LOG: the names deleted
 * ("(none)": a record without a name). */
#define _GNU_SOURCE
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/file.h>

static struct { DIR *dir; char *names; char *next; struct dirent de; } open_dirs[64];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static const char *log_file( void ) { return getenv( "DEAD_ENTRIES_LOG" ); }

/* the folder's own name for the log: its path without the links in it */
static int dead_folder( const char *path, char *real )
{
    const char *part = getenv( "DEAD_ENTRIES_IN" );
    return part && log_file() && realpath( path, real ) && strstr( real, part );
}

static void note_deleted( const char *path )
{
    char copy[4096], real[4096], line[8300], *slash;
    int fd;

    snprintf( copy, sizeof(copy), "%s", path );
    if (copy[0] != '/' || !(slash = strrchr( copy, '/' ))) return;
    *slash = 0;
    if (!dead_folder( copy, real )) return;
    if ((fd = open( log_file(), O_WRONLY | O_APPEND | O_CREAT, 0644 )) < 0) return;
    snprintf( line, sizeof(line), "%s\t%s\n", real, slash + 1 );
    if (write( fd, line, strlen( line ) ) < 0) perror( "deadentries" );
    close( fd );
}

int unlink( const char *path )
{
    static int (*real_unlink)( const char * );
    int ret;
    if (!real_unlink) real_unlink = dlsym( RTLD_NEXT, "unlink" );
    if (!(ret = real_unlink( path ))) note_deleted( path );
    return ret;
}

static char *read_log( const char *folder )
{
    FILE *f = fopen( log_file(), "r" );
    char line[8300], *out = calloc( 1, 1 );
    size_t len = strlen( folder ), used = 0;

    while (f && fgets( line, sizeof(line), f ))
    {
        line[strcspn( line, "\n" )] = 0;
        if (strncmp( line, folder, len ) || line[len] != '\t') continue;
        out = realloc( out, used + strlen( line + len + 1 ) + 2 );
        strcpy( out + used, line + len + 1 );
        used += strlen( line + len + 1 ) + 1;
        out[used] = 0;  /* (an empty name ends the list) */
    }
    if (f) fclose( f );
    return out;
}

struct dirent *readdir( DIR *dir )
{
    static struct dirent *(*real_readdir)( DIR * );
    struct dirent *de;
    char link[64], path[4096], real[4096];
    ssize_t len;
    int i, slot = -1;

    if (!real_readdir) real_readdir = dlsym( RTLD_NEXT, "readdir" );
    if ((de = real_readdir( dir ))) return de;
    pthread_mutex_lock( &lock );
    for (i = 0; i < 64; i++)
    {
        if (open_dirs[i].dir == dir) break;
        if (slot < 0 && !open_dirs[i].dir) slot = i;
    }
    if (i == 64)
    {
        snprintf( link, sizeof(link), "/proc/self/fd/%d", dirfd( dir ) );
        if (slot < 0 || (len = readlink( link, path, sizeof(path) - 1 )) <= 0) goto done;
        path[len] = 0;
        if (!dead_folder( path, real )) goto done;
        i = slot;
        open_dirs[i].dir = dir;
        open_dirs[i].names = open_dirs[i].next = read_log( real );
    }
    if (*open_dirs[i].next)
    {
        memset( &open_dirs[i].de, 0, sizeof(open_dirs[i].de) );
        snprintf( open_dirs[i].de.d_name, sizeof(open_dirs[i].de.d_name), "%s", open_dirs[i].next );
        if (!strcmp( open_dirs[i].next, "(none)" )) open_dirs[i].de.d_name[0] = 0;
        open_dirs[i].de.d_type = DT_REG;
        open_dirs[i].de.d_reclen = sizeof(open_dirs[i].de);
        open_dirs[i].next += strlen( open_dirs[i].next ) + 1;
        de = &open_dirs[i].de;
    }
done:
    pthread_mutex_unlock( &lock );
    return de;
}

int closedir( DIR *dir )
{
    static int (*real_closedir)( DIR * );
    int i;
    if (!real_closedir) real_closedir = dlsym( RTLD_NEXT, "closedir" );
    pthread_mutex_lock( &lock );
    for (i = 0; i < 64; i++)
        if (open_dirs[i].dir == dir) { free( open_dirs[i].names ); open_dirs[i].dir = NULL; }
    pthread_mutex_unlock( &lock );
    return real_closedir( dir );
}

void rewinddir( DIR *dir )
{
    static void (*real_rewinddir)( DIR * );
    int i;
    if (!real_rewinddir) real_rewinddir = dlsym( RTLD_NEXT, "rewinddir" );
    pthread_mutex_lock( &lock );
    for (i = 0; i < 64; i++)
        if (open_dirs[i].dir == dir) open_dirs[i].next = open_dirs[i].names;
    pthread_mutex_unlock( &lock );
    real_rewinddir( dir );
}
