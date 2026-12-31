/* WinePS4's eboot.bin: starts the app proper, /app0/wineps4.bin.
 *
 * The PS4 maps every eboot like this one (ET_SCE_DYNEXEC, what create-fself writes) at 0x400000,
 * where 32-bit Windows programs without relocations must load. wineps4.bin is an ET_SCE_EXEC image
 * linked at 0x60000000 (app/CMakeLists.txt, app/package.sh), which the kernel maps where it was
 * linked; the base probe (baseprobe/) showed that it runs there, started this way, and that
 * 0x400000 is then free. */
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

int sceSystemServiceLoadExec( const char *path, const char *args[] );

/* (v01.65) a line before the start too, on the disk by then: with none, a start that failed later looked like one where
 * even this never ran */
static void say( const char *text, unsigned int code )
{
    char line[160];
    const int fd = open( "/data/WinePS4/launcher.log", O_WRONLY | O_CREAT | O_APPEND, 0666 );
    const int n = snprintf( line, sizeof(line), "launcher: v" WINEPS4_VERSION ", time %lld: %s (%08x)\n", (long long)time( NULL ),
                            text, code );

    if (fd < 0) return;
    if (write( fd, line, n ) == n) fsync( fd );
    close( fd );
}

int main( void )
{
    int r;

    mkdir( "/data/WinePS4", 0777 );
    rename( "/data/WinePS4/launcher.log", "/data/WinePS4/launcher-prev.log" );
    say( "starts /app0/wineps4.bin", 0 );
    r = sceSystemServiceLoadExec( "/app0/wineps4.bin", NULL );
    say( "/app0/wineps4.bin did not start", (unsigned int)r );  /* (still here) */
    return 1;
}
