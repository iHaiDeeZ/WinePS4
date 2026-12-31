/* A folder's records of files deleted from it (v01.66): run under tests/deadentries-preload.c by tests/deadentries.sh. */
#include <windows.h>
#include <stdio.h>

static int failures;
static void check( int ok, const char *what )
{
    if (!ok) printf( "FAILED: %s (error %lu)\n", what, GetLastError() );
    else printf( "ok: %s\n", what );
    failures += !ok;
}

static int make( const char *name, DWORD disposition )
{
    DWORD done;
    HANDLE file = CreateFileA( name, GENERIC_WRITE, 0, NULL, disposition, 0, NULL );
    if (file == INVALID_HANDLE_VALUE) return 0;
    WriteFile( file, "x", 1, &done, NULL );
    return CloseHandle( file );
}

static int count( const char *mask )
{
    WIN32_FIND_DATAA data;
    int n = 0;
    HANDLE find = FindFirstFileA( mask, &data );
    if (find == INVALID_HANDLE_VALUE) return -(int)GetLastError();
    do { if (data.cFileName[0] != '.') n++; } while (FindNextFileA( find, &data ));
    FindClose( find );
    return n;
}

int main( void )
{
    char name[64];
    int i;

    CreateDirectoryA( "deadtest", NULL );
    for (i = 0; i < 40; i++) { sprintf( name, "deadtest\\File %d.dat", i ); make( name, CREATE_NEW ); }
    check( count( "deadtest\\*" ) == 40, "40 files" );
    for (i = 0; i < 40; i++) { sprintf( name, "deadtest\\File %d.dat", i ); DeleteFileA( name ); }
    check( count( "deadtest\\*.dat" ) == -ERROR_FILE_NOT_FOUND, "all deleted: no file found" );
    check( make( "deadtest\\File 7.dat", CREATE_NEW ), "a deleted file made again as a new one" );
    check( make( "deadtest\\FILE 8.DAT", CREATE_NEW ), "the same in capitals" );
    SetLastError( 0 );
    check( !make( "deadtest\\file 8.dat", CREATE_NEW ) && GetLastError() == ERROR_FILE_EXISTS, "one that exists isn't made anew" );
    check( count( "deadtest\\*.dat" ) == 2, "each found once" );
    check( make( "deadtest\\file 9.dat", OPEN_ALWAYS ), "a deleted one opened or made" );
    SetLastError( 0 );
    check( !RemoveDirectoryA( "deadtest" ) && GetLastError() == ERROR_DIR_NOT_EMPTY, "a folder with files stays" );
    DeleteFileA( "deadtest\\File 7.dat" ); DeleteFileA( "deadtest\\File 8.dat" ); DeleteFileA( "deadtest\\File 9.dat" );
    check( RemoveDirectoryA( "deadtest" ), "the empty folder removed" );
    check( GetFileAttributesA( "deadtest" ) == INVALID_FILE_ATTRIBUTES, "it is gone" );
    printf( "%s\n", failures ? "deadentries: FAILED" : "deadentries: ok" );
    return failures;
}
