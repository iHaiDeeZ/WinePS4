/* Folder descriptors that one process opens (wineserver) and another uses (the program), as WinePS4 has it
 * (port/ps4_wine_dirs.c as it is, its log in a folder of this test): the program lists the folder it was given, also
 * after it was renamed, renamed back or deleted, and when a new folder got a deleted one's number (v01.65).
 *   clang -fsanitize=address,undefined -Iport/include tests/dirs.c -o /tmp/dirs && /tmp/dirs */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#define TOP "/tmp/wineps4-dirs"
#define FOLDER_LOG TOP "/log"
#include "../port/ps4_wine_dirs.c"

void ps4_park_stats( unsigned int s[4] ) { s[0] = s[1] = s[2] = s[3] = 0; }

static int link_fd[2];

static void send_fd( int s, int fd )
{
    char c = 0;
    struct iovec v = { &c, 1 };
    union { struct cmsghdr a; char b[CMSG_SPACE( sizeof(int) )]; } u = { { 0 } };
    struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1, .msg_control = u.b, .msg_controllen = sizeof(u.b) };
    struct cmsghdr *h = CMSG_FIRSTHDR( &m );

    h->cmsg_level = SOL_SOCKET, h->cmsg_type = SCM_RIGHTS, h->cmsg_len = CMSG_LEN( sizeof(int) );
    memcpy( CMSG_DATA( h ), &fd, sizeof(int) );
    assert( sendmsg( s, &m, 0 ) == 1 );
}

static int server_open( const char *path )
{
    char c, name[256] = "";
    struct iovec v = { &c, 1 };
    union { struct cmsghdr a; char b[CMSG_SPACE( sizeof(int) )]; } u = { { 0 } };
    struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1, .msg_control = u.b, .msg_controllen = sizeof(u.b) };
    int fd = -1;

    strcpy( name, path );
    assert( write( link_fd[0], name, sizeof(name) ) == sizeof(name) );
    assert( recvmsg( link_fd[0], &m, 0 ) == 1 && CMSG_FIRSTHDR( &m ) );
    memcpy( &fd, CMSG_DATA( CMSG_FIRSTHDR( &m ) ), sizeof(int) );
    return fd;
}

static void lists( const char *path )  /* what NtQueryDirectoryFile does first */
{
    char at[1024] = "?";
    const int fd = server_open( path );

    if (ps4_wine_fchdir( fd )) printf( "%s: %s\n", path, strerror( errno ) ), exit( 1 );
    assert( getcwd( at, sizeof(at) ) );
    if (strcmp( at, path )) printf( "%s: went to %s\n", path, at ), exit( 1 );
    close( fd );
    assert( !chdir( "/" ) );
}

int main( void )
{
    struct stat old, new;
    char name[256] = "";
    int fd, i;

    assert( !system( "rm -rf " TOP " && mkdir " TOP ) );
    ps4_dirs_reset();
    assert( !socketpair( AF_UNIX, SOCK_SEQPACKET, 0, link_fd ) );
    if (!fork())
    {
        while (read( link_fd[1], name, sizeof(name) ) == sizeof(name) && name[0])
        {
            fd = ps4_wine_open( name, O_RDONLY );
            send_fd( link_fd[1], fd );
            close( fd );
        }
        _exit( 0 );
    }
    /* renamed, and the old name another folder's */
    assert( !mkdir( TOP "/first", 0755 ) );
    lists( TOP "/first" );
    assert( !rename( TOP "/first", TOP "/second" ) );
    lists( TOP "/second" );
    assert( !mkdir( TOP "/first", 0755 ) );
    lists( TOP "/second" );
    lists( TOP "/first" );
    /* renamed and back, the program itself having seen the name between */
    assert( !rename( TOP "/first", TOP "/between" ) );
    assert( (fd = ps4_wine_open( TOP "/between", O_RDONLY )) >= 0 );
    close( fd );
    assert( !rename( TOP "/between", TOP "/first" ) );
    lists( TOP "/first" );
    /* deleted while it is open: gone, not "not opened by path" */
    fd = server_open( TOP "/first" );
    assert( !rmdir( TOP "/first" ) );
    errno = 0;
    assert( ps4_wine_fchdir( fd ) == -1 && errno == ENOENT );
    close( fd );
    /* numbers of deleted folders used again */
    for (i = 0; i < 50; i++)
    {
        snprintf( name, sizeof(name), TOP "/made%d", i );
        assert( !stat( i ? name : TOP "/second", i ? &new : &old ) || i );
        assert( !mkdir( name, 0755 ) && !stat( name, &new ) );
        lists( name );
        assert( !rmdir( name ) );
    }
    memset( name, 0, sizeof(name) );
    assert( write( link_fd[0], name, sizeof(name) ) == sizeof(name) );
    wait( NULL );
    puts( "folders by descriptor: ok" );
    return 0;
}
