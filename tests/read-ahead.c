/* Reading ahead (WINEPS4_READ_AHEAD, ntdll/unix/file.c) without the rest of Wine: a menu reads some places of the file again
 * and again (its music), which a later part of the list has once more; the level that comes next in the list has to be
 * there all the same, and a part of the list that is left out has to be left out here too, also by a program that reads
 * a little at a time. Last, the app runs short of memory while some is held for reads to come: it goes back.
 * W=<Wine's source>:
 *
 * sed -n '/^#define RA_MIN_FILE/,/^ \*  *NtReadFile/p' $W/dlls/ntdll/unix/file.c | sed '$d' | sed '$d' > /tmp/read-ahead.inc
 * clang -O1 -g -w -D__PS4_WINE__ -fsanitize=address,undefined '-DRA="/tmp/read-ahead.inc"' tests/read-ahead.c -o /tmp/wineps4-read-ahead -lpthread \
 *     && /tmp/wineps4-read-ahead <an empty folder>            (WINEPS4_READ_AHEAD_STEADY=0: fails, as v01.57 did) */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
typedef int BOOL; typedef unsigned int ULONG; typedef void *HANDLE; typedef unsigned short WCHAR;
#define TRUE 1
#define FALSE 0
#define max(a,b) ((a) > (b) ? (a) : (b))
#define min(a,b) ((a) < (b) ? (a) : (b))
#define ERR(...) fprintf( stderr, __VA_ARGS__ )
#define TRACE(...) do {} while (0)
typedef struct { unsigned short Length; WCHAR *Buffer; } UNICODE_STRING;
static WCHAR name_w[] = {'t','.','e','x','e'};
static struct params { UNICODE_STRING ImagePathName; } params = {{10, name_w}};
static struct { struct params *ProcessParameters; } peb_ = {&params}, *peb = &peb_;
static const char *config_dir, *file_name;
static BOOL in_wow64_call(void) { return 0; }
static void server_enter_uninterrupted_section( pthread_mutex_t *m, sigset_t *s ) { pthread_mutex_lock( m ); }
static void server_leave_uninterrupted_section( pthread_mutex_t *m, sigset_t *s ) { pthread_mutex_unlock( m ); }
static int server_get_unix_name( HANDLE h, char **n ) { *n = strdup( file_name ); return 0; }
static _Atomic unsigned long long free_memory = 2000ull << 20;
unsigned long long ps4_vm_direct_total_free( void ) { return free_memory; }
#include RA

#define SIZE   0x40000
#define START  1000   /* reads of the program's start, */
#define MUSIC  40     /* its menu's music, */
#define LEVEL  400    /* the level's, */
#define REST   2000   /* and what was played after that, with the music in it once more */
#define MB     128

static int fd, own;
static void get( int place )
{
    static char buffer[SIZE];
    int result = 0;
    if (!read_ahead( 0, fd, buffer, SIZE, (off_t)place * SIZE, &result )) { own++; result = pread( fd, buffer, SIZE, (off_t)place * SIZE ); }
    if (result != SIZE || *(int *)buffer != place) { printf( "read-ahead: wrong data at %d\n", place ); exit( 1 ); }
}

/* reads count places; how many of them were in memory before they were asked for */
static int there( int from, int count, int slow )
{
    const unsigned long long waited = ra_waits;
    const int before = own;
    for (int i = 0; i < count; i++)
    {
        get( from + i );
        if (slow && i % 3 == 2) usleep( 500000 );
    }
    return count - (own - before) - (int)((ra_waits - waited) / SIZE);
}

static int buffers_held(void)
{
    int n;

    pthread_mutex_lock( &ra_mutex );
    n = ra_used;
    pthread_mutex_unlock( &ra_mutex );
    return n;
}

int main( int argc, char **argv )
{
    const int all = START + MUSIC + LEVEL + REST;
    char path[500], list[500];
    FILE *f;
    int i, k, level, part, slow, held, left;

    if (argc != 2) return 2;
    config_dir = argv[1];
    snprintf( path, sizeof(path), "%s/big", config_dir );
    file_name = path;
    if ((fd = open( path, O_RDWR | O_CREAT | O_TRUNC, 0644 )) == -1 || ftruncate( fd, (off_t)all * SIZE )) return 2;
    for (i = 0; i < all; i++) if (pwrite( fd, &i, 4, (off_t)i * SIZE ) != 4) return 2;
    struct timespec old[2] = {{time( NULL ) - 1000}, {time( NULL ) - 1000}};
    futimens( fd, old );
    sleep( 4 );  /* (a file written to in the last seconds isn't read ahead) */
    snprintf( list, sizeof(list), "%s/readahead", config_dir );
    mkdir( list, 0777 );
    strcat( list, "/t.exe.txt" );
    f = fopen( list, "w" );
    fprintf( f, "F 0 %llx %s\n", (unsigned long long)all * SIZE, path );
    for (i = 0; i < all; i++)
    {
        fprintf( f, "R 0 %llx %x\n", (unsigned long long)i * SIZE, SIZE );
        k = i - (START + MUSIC + LEVEL + 1200);
        if (k >= 0 && k < MUSIC)  /* the music, and pictures the start had read */
            fprintf( f, "R 0 %llx %x\nR 0 %llx %x\n", (unsigned long long)(START + k) * SIZE, SIZE,
                     (unsigned long long)(100 + k) * SIZE, SIZE );
    }
    fclose( f );
    setenv( "WINEPS4_READ_AHEAD", "128", 1 );

    for (i = 0; i < START; i++) get( i );
    for (k = 0; k < 3; k++)                     /* the menu: its music goes round */
        for (i = 0; i < MUSIC; i++) { get( START + i ); usleep( i % 10 ? 1000 : 600000 ); }
    for (i = 0; i < MUSIC; i++) get( 100 + i );  /* the player picks something: pictures again, without a pause */
    for (i = 0; i < 40; i++) get( START + MUSIC + LEVEL + 300 + i );  /* and some the list has only after the level */
    sleep( 1 );
    level = there( START + MUSIC, LEVEL, 0 );
    printf( "read-ahead: of the level's %d reads %d were there\n", LEVEL, level );
    /* another part than the last time: 600 reads further on; after some of them the rest is there */
    there( START + MUSIC + LEVEL + 600, 80, 0 );
    sleep( 2 );
    part = there( START + MUSIC + LEVEL + 680, 200, 0 );
    printf( "read-ahead: of the other part's 200 reads %d were there\n", part );
    /* 500 more left out, and now a few reads at a time with pauses, as a game goes through its world */
    there( START + MUSIC + LEVEL + 1340, 72, 1 );
    slow = there( START + MUSIC + LEVEL + 1412, 30, 1 );
    printf( "read-ahead: of 30 slow reads after a part left out %d were there\n", slow );
    sleep( 2 );
    held = buffers_held();
    free_memory = 400ull << 20;
    sleep( 5 );
    printf( "read-ahead: short of memory: %d buffers held before, %d after\n", held, (left = buffers_held()) );
    get( 5 );
    unlink( path );
    if (held < 32 || left) { printf( "read-ahead: FAILED\n" ); return 1; }
    if (level < LEVEL * 9 / 10 || part < 180 || slow < 25) { printf( "read-ahead: FAILED\n" ); return 1; }
    printf( "read-ahead: ok\n" );
    return 0;
}
