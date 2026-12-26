/* Mesa's shader pack (patches/mesa-ps4-pack.patch, src/util/disk_cache_pack.h) without the rest of Mesa: what a
 * program finds in it at its next start, after it was killed, with a damaged file, another driver, two processes and a
 * full disk's half record. M=<Mesa's source>/src/util:
 *
 * clang -O1 -g -I$M -fsanitize=address,undefined tests/shader-pack.c -o /tmp/wineps4-shader-pack -lpthread \
 *     && /tmp/wineps4-shader-pack <an empty folder> */
#define _GNU_SOURCE
#include "disk_cache_pack.h"
#undef NDEBUG
#include <assert.h>
#include <signal.h>
#include <sys/wait.h>

uint32_t util_hash_crc32( const void *data, size_t size )
{
    uint32_t crc = ~0u;
    for (const uint8_t *p = data; size--; p++)
    {
        crc ^= *p;
        for (int i = 0; i < 8; i++) crc = crc >> 1 ^ (crc & 1 ? 0xedb88320 : 0);
    }
    return ~crc;
}

#define SHADERS 1500
static char folder[400], pack_name[500];
static int opens;

static void make_key( int i, uint8_t key[20] )
{
    uint32_t x = i * 0x9e3779b9u + 1;
    for (int k = 0; k < 20; k++) x = x * 1664525 + 1013904223, key[k] = x >> 24;
}
static size_t item_size( int i ) { return i % 500 == 7 ? 3000000 : 200 + (i * 7919u) % 12000; }
static uint8_t item_byte( int i, size_t at ) { return (at >> 3) * 31 + at + i; }
static const char *item_name( int i ) { static __thread char n[500]; snprintf( n, sizeof(n), "%s/%d", folder, i ); return n; }

static bool start( int (*routine)(void *) )
{
    pthread_t t;
    return !pthread_create( &t, NULL, (void *(*)(void *))routine, NULL ) && !pthread_detach( t );
}

/* disk_cache.c's load_item_with_pack */
static bool get( int i )
{
    struct pack_block *block;
    uint8_t key[20], *item;
    size_t size;

    make_key( i, key );
    if ((item = pack_take( key, &size, &block )))
    {
        assert( size == item_size( i ));
        for (size_t k = 0; k < size; k++) assert( item[k] == item_byte( i, k ));
        pack_done( block );
        return true;
    }
    opens++;
    pack_add( key, item_name( i ));
    return false;
}

static void *getter( void *arg )
{
    long n = (long)arg;
    for (int i = n; i < SHADERS; i += 4) get( i );
    return NULL;
}

/* a start of the program: a process of its own, killed at its end. Returns the shaders that came from the pack. */
static int run( const char *id, int from, int to, int cut )
{
    int fd[2], from_pack = 0, status;
    assert( !pipe( fd ));
    if (!fork())
    {
        pack_open( id, strlen( id ), start );
        assert( pack_is_for( id, strlen( id )) && !pack_is_for( "other", 5 ));
        for (int i = from; i < to; i++) from_pack += get( i );
        for (int i = from; i < to; i += 100) assert( !get( i ));  /* a second time: the cache's own file */
        if (cut) { struct pack_record r = {PACK_RECORD, 5000}; assert( write( pack.fd, &r, sizeof(r) - 5 ) > 0 ); }
        assert( write( fd[1], &from_pack, 4 ) == 4 );
        kill( getpid(), SIGKILL );
    }
    assert( read( fd[0], &from_pack, 4 ) == 4 );
    close( fd[0] ), close( fd[1] );
    wait( &status );
    return from_pack;
}

int main( int argc, char **argv )
{
    struct stat st, st2;
    int n;

    assert( argc == 2 );
    snprintf( folder, sizeof(folder), "%s", argv[1] );
    snprintf( pack_name, sizeof(pack_name), "%s/t.pack", argv[1] );
    unlink( pack_name );
    for (int i = 0; i < SHADERS; i++)
    {
        FILE *f = fopen( item_name( i ), "w" );
        for (size_t k = 0; k < item_size( i ); k++) putc( item_byte( i, k ), f );
        fclose( f );
    }
    setenv( "MESA_SHADER_PACK", pack_name, 1 );
    assert( run( "driver 1", 0, 1000, 0 ) == 0 );
    assert( run( "driver 1", 0, 1000, 1 ) == 1000 );          /* all of them, and it leaves half a record */
    stat( pack_name, &st );
    assert( run( "driver 1", 0, 1200, 0 ) == 1000 );          /* cut off, and the new ones added */
    assert( run( "driver 1", 0, SHADERS, 0 ) == 1200 );
    assert( run( "driver 1", 0, SHADERS, 0 ) == SHADERS );
    stat( pack_name, &st2 );
    assert( st2.st_size > st.st_size );

    /* two at once: the first to add something writes, both have what was there */
    unlink( item_name( SHADERS ));
    for (int i = SHADERS; i < SHADERS + 2; i++)
    {
        FILE *f = fopen( item_name( i ), "w" );
        for (size_t k = 0; k < item_size( i ); k++) putc( item_byte( i, k ), f );
        fclose( f );
    }
    if (!fork())
    {
        pack_open( "driver 1", 8, start );
        assert( get( 5 ) && !get( SHADERS ) && pack.locked );
        usleep( 3000000 );
        _exit( 0 );
    }
    stat( pack_name, &st );
    for (st2 = st, n = 0; st2.st_size == st.st_size && n < 1000; n++) usleep( 10000 ), stat( pack_name, &st2 );
    assert( st2.st_size > st.st_size );
    if (!fork())
    {
        pack_open( "driver 1", 8, start );
        assert( get( 6 ) && get( SHADERS ) && !get( SHADERS + 1 ) && !pack.locked && !pack.writes );
        _exit( 0 );
    }
    for (int i = 0; i < 2; i++) { wait( &n ); assert( WIFEXITED( n ) && !WEXITSTATUS( n )); }
    stat( pack_name, &st );
    assert( st.st_size == st2.st_size );

    /* the first only opened it (a launcher of the same name): it isn't in the way of the one that works */
    if (!fork())
    {
        pack_open( "driver 1", 8, start );
        usleep( 4000000 );
        assert( !pack.locked );
        /* and now it has something too: the file isn't what it read any more */
        assert( !get( SHADERS + 1 ) && !pack.writes );
        /* nor does it keep the others from it */
        const int other = open( pack_name, O_RDWR );
        assert( other != -1 && !flock( other, LOCK_EX | LOCK_NB ));
        _exit( 0 );
    }
    usleep( 1500000 );
    n = run( "driver 1", SHADERS, SHADERS + 2, 0 );
    assert( n == 1 );
    wait( &n );
    assert( WIFEXITED( n ) && !WEXITSTATUS( n ));
    assert( run( "driver 1", SHADERS, SHADERS + 2, 0 ) == 2 );

    /* four threads that ask while it is read; the memory of what was taken is free again (ASan: used after free) */
    if (!fork())
    {
        pthread_t t[4];
        opens = 0;
        pack_open( "driver 1", 8, start );
        for (long i = 0; i < 4; i++) pthread_create( t + i, NULL, getter, (void *)i );
        for (int i = 0; i < 4; i++) pthread_join( t[i], NULL );
        assert( !opens && pack.given == SHADERS );
        _exit( 0 );
    }
    wait( &n );
    assert( WIFEXITED( n ) && !WEXITSTATUS( n ));

    /* a damaged byte: what is before it is good, the rest is written again */
    n = open( pack_name, O_RDWR );
    assert( pwrite( n, "damage", 6, st.st_size / 2 ) == 6 );
    close( n );
    n = run( "driver 1", 0, SHADERS, 0 );
    printf( "damaged in the middle: %d of %d still good\n", n, SHADERS );
    assert( n > 100 && n < SHADERS );
    assert( run( "driver 1", 0, SHADERS, 0 ) == SHADERS );

    /* another driver: nothing of the old one's, and its own from then on */
    assert( run( "driver 2", 0, 300, 0 ) == 0 );
    assert( run( "driver 2", 0, 300, 0 ) == 300 );
    stat( pack_name, &st2 );
    assert( st2.st_size < st.st_size );

    /* without the variable: off */
    unsetenv( "MESA_SHADER_PACK" );
    pack_open( "driver 1", 8, start );
    assert( !pack_is_for( "driver 1", 8 ));
    printf( "shader pack: ok\n" );
    return 0;
}
