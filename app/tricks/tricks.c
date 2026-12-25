/*
 * WinePS4's Windows components installer (Library > Windows components, as winetricks does on a PC).
 *
 * The desktop downloads a component's files (checking each one's sha256), writes its steps from the
 * catalog (app/tricks/tricks.txt, and the user's /data/WinePS4/tricks.txt) to a job file and runs
 *     tricks.exe Z:\data\WinePS4\tricks\job.txt
 * Next to the job file: downloads\ (the files), temp\ (scratch, emptied before and after), status.txt (the
 * step now, which the page shows), result.txt ("ok", or "failed" and why) and tricks.log (appended).
 *
 * The job file: id=, title=, then one step= line per step, run in order:
 *   run <file> [arguments]            a program (an .msi with msiexec /i), waited for; exit codes 0, 1638,
 *                                     1641 and 3010 are success (installers' "already there" and "restart")
 *   extract <archive> <pattern> <to>  the files whose names match pattern (* and ?, any case; a,b for either)
 *                                     out of a .cab, a program with cabinets in it (self-extracting, Burn
 *                                     bundles) or a .zip;
 *                                     archive may end in a pattern (temp/x86/ *.cab). Names come out lower case,
 *                                     without the archive's folders
 *   copy <from> <to>                  one file (to: a folder keeps its name)
 *   font <file> <name>                fonts\<file> registered as "<name> (TrueType)"
 *   override <mode> <dll> ...         HKCU\Software\Wine\DllOverrides (native,builtin / native / builtin / disabled)
 *   regsvr32 <folder>/<pattern> ...   DllRegisterServer of each, one folder per step (syswow64's regsvr32 there)
 * Paths start with system32 (64-bit DLLs), syswow64 (32-bit DLLs), fonts, windows, programs (Program
 * Files), programs32 (Program Files (x86)), temp or downloads; anything else is in downloads.
 *
 * Build: app/tricks/build.sh (mingw, with Wine's zlib for the .zip files)
 */
#define WIN32_LEAN_AND_MEAN
#ifndef UNICODE
#define UNICODE
#endif
#include <windows.h>
#include <fcntl.h>
#include <fdi.h>
#include <shellapi.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <tlhelp32.h>
#include "zlib.h"

#define PATHLEN 1024

static char job_dir[PATHLEN], downloads[PATHLEN], temp_dir[PATHLEN];
static FILE *log_file;
static char failure[2048];

/* --- Text ------------------------------------------------------------------------------------------- */

static void wide(const char *s, WCHAR *out, int n)
{
    if (!MultiByteToWideChar( CP_UTF8, 0, s, -1, out, n )) out[0] = 0;
}

static void utf8(const WCHAR *s, char *out, int n)
{
    if (!WideCharToMultiByte( CP_UTF8, 0, s, -1, out, n, NULL, NULL )) out[0] = 0;
}

static void say( const char *fmt, ... )
{
    va_list args;
    SYSTEMTIME t;

    if (!log_file) return;
    GetLocalTime( &t );
    fprintf( log_file, "%02u:%02u:%02u ", t.wHour, t.wMinute, t.wSecond );
    va_start( args, fmt );
    vfprintf( log_file, fmt, args );
    va_end( args );
    fputc( '\n', log_file );
    fflush( log_file );
}

/* what went wrong: the step's error (the first one kept) */
static int fail( const char *fmt, ... )
{
    va_list args;

    if (failure[0]) return 0;
    va_start( args, fmt );
    vsnprintf( failure, sizeof(failure), fmt, args );
    va_end( args );
    say( "  failed: %s", failure );
    return 0;
}

static void write_text( const char *name, const char *text )
{
    char path[PATHLEN], tmp[PATHLEN];
    WCHAR wpath[PATHLEN], wtmp[PATHLEN];
    FILE *f;

    snprintf( path, sizeof(path), "%s\\%s", job_dir, name );
    snprintf( tmp, sizeof(tmp), "%s.tmp", path );
    wide( path, wpath, PATHLEN );
    wide( tmp, wtmp, PATHLEN );
    if (!(f = _wfopen( wtmp, L"wb" ))) return;
    fputs( text, f );
    fclose( f );
    MoveFileExW( wtmp, wpath, MOVEFILE_REPLACE_EXISTING );
}

static void status( const char *fmt, ... )
{
    char text[1024];
    va_list args;

    va_start( args, fmt );
    vsnprintf( text, sizeof(text), fmt, args );
    va_end( args );
    write_text( "status.txt", text );
}

static char lower_char( char c ) { return c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c; }

static void lower( char *s ) { for (; *s; s++) *s = lower_char( *s ); }

/* * and ?, any case */
static int match( const char *pat, const char *name )
{
    if (!*pat) return !*name;
    if (*pat == '*')
    {
        for (;; name++)
        {
            if (match( pat + 1, name )) return 1;
            if (!*name) return 0;
        }
    }
    if (!*name) return 0;
    if (*pat != '?' && lower_char( *pat ) != lower_char( *name )) return 0;
    return match( pat + 1, name + 1 );
}

/* one of a comma-separated list of patterns */
static int match_any( const char *patterns, const char *name )
{
    char one[512];
    const char *p = patterns;

    while (*p)
    {
        size_t len = strcspn( p, "," );
        snprintf( one, sizeof(one), "%.*s", (int)(len < sizeof(one) ? len : sizeof(one) - 1), p );
        if (one[0] && match( one, name )) return 1;
        p += len;
        if (*p == ',') p++;
    }
    return 0;
}

static const char *base_name( const char *path )
{
    const char *p = path, *s;
    for (s = path; *s; s++) if (*s == '\\' || *s == '/') p = s + 1;
    return p;
}

/* the next word of *line (a "quoted one" may have spaces) */
static char *next_word( char **line )
{
    char *p = *line, *start;

    while (*p == ' ' || *p == '\t') p++;
    if (!*p) { *line = p; return NULL; }
    if (*p == '"')
    {
        start = ++p;
        while (*p && *p != '"') p++;
    }
    else
    {
        start = p;
        while (*p && *p != ' ' && *p != '\t') p++;
    }
    if (*p) *p++ = 0;
    *line = p;
    return start;
}

static char *rest( char *line )
{
    while (*line == ' ' || *line == '\t') line++;
    return line;
}

/* --- Files ------------------------------------------------------------------------------------------ */

static int file_exists( const char *path )
{
    WCHAR w[PATHLEN];
    DWORD a;

    wide( path, w, PATHLEN );
    a = GetFileAttributesW( w );
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static int dir_exists( const char *path )
{
    WCHAR w[PATHLEN];
    DWORD a;

    wide( path, w, PATHLEN );
    a = GetFileAttributesW( w );
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

static void make_dirs( const char *path )
{
    char part[PATHLEN];
    WCHAR w[PATHLEN];
    size_t i;

    for (i = 0; path[i] && i < sizeof(part) - 1; i++)
    {
        part[i] = path[i];
        if ((path[i] == '\\' || path[i] == '/') && i > 2)
        {
            part[i] = 0;
            wide( part, w, PATHLEN );
            CreateDirectoryW( w, NULL );
            part[i] = '\\';
        }
    }
    part[i] = 0;
    wide( part, w, PATHLEN );
    CreateDirectoryW( w, NULL );
}

static void remove_tree( const char *path )
{
    char pattern[PATHLEN], child[PATHLEN], name[MAX_PATH * 3];
    WCHAR w[PATHLEN];
    WIN32_FIND_DATAW fd;
    HANDLE find;

    snprintf( pattern, sizeof(pattern), "%s\\*", path );
    wide( pattern, w, PATHLEN );
    if ((find = FindFirstFileW( w, &fd )) != INVALID_HANDLE_VALUE)
    {
        do
        {
            if (!wcscmp( fd.cFileName, L"." ) || !wcscmp( fd.cFileName, L".." )) continue;
            utf8( fd.cFileName, name, sizeof(name) );
            snprintf( child, sizeof(child), "%s\\%s", path, name );
            wide( child, w, PATHLEN );
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) remove_tree( child );
            else
            {
                SetFileAttributesW( w, FILE_ATTRIBUTE_NORMAL );
                DeleteFileW( w );
            }
        } while (FindNextFileW( find, &fd ));
        FindClose( find );
    }
    wide( path, w, PATHLEN );
    RemoveDirectoryW( w );
}

/* a step's path: system32/..., syswow64/..., fonts/..., windows/..., temp/..., downloads/..., or in
 * downloads. The folder's own name alone is the folder. */
static int resolve( const char *spec, char *out, size_t n )
{
    WCHAR w[PATHLEN];
    char root[PATHLEN], first[64];
    const char *slash = strchr( spec, '/' ), *tail;
    size_t len = slash ? (size_t)(slash - spec) : strlen( spec ), i;

    tail = slash ? slash + 1 : "";
    snprintf( first, sizeof(first), "%.*s", (int)(len < sizeof(first) ? len : sizeof(first) - 1), spec );
    lower( first );
    if (!strcmp( first, "system32" )) { GetSystemDirectoryW( w, PATHLEN ); utf8( w, root, sizeof(root) ); }
    else if (!strcmp( first, "syswow64" ))
    {
        if (!GetSystemWow64DirectoryW( w, PATHLEN )) return fail( "this Windows has no 32-bit side (syswow64)" );
        utf8( w, root, sizeof(root) );
    }
    else if (!strcmp( first, "fonts" ) || !strcmp( first, "windows" ))
    {
        GetWindowsDirectoryW( w, PATHLEN );
        utf8( w, root, sizeof(root) );
        if (first[0] == 'f') strncat( root, "\\Fonts", sizeof(root) - strlen( root ) - 1 );
    }
    else if (!strcmp( first, "programs" ) || !strcmp( first, "programs32" ))
    {
        if (!GetEnvironmentVariableW( first[8] ? L"ProgramFiles(x86)" : L"ProgramFiles", w, PATHLEN ))
            return fail( "no %s folder", first );
        utf8( w, root, sizeof(root) );
    }
    else if (!strcmp( first, "temp" )) snprintf( root, sizeof(root), "%s", temp_dir );
    else if (!strcmp( first, "downloads" )) snprintf( root, sizeof(root), "%s", downloads );
    else
    {
        snprintf( root, sizeof(root), "%s", downloads );
        tail = spec;
    }
    if (*tail) snprintf( out, n, "%s\\%s", root, tail );
    else snprintf( out, n, "%s", root );
    for (i = 0; out[i]; i++) if (out[i] == '/') out[i] = '\\';
    return 1;
}

/* the files a path with a pattern in its last part stands for */
typedef void (*each_file)( const char *path, void *ctx );

static int for_each_match( const char *spec, each_file fn, void *ctx )
{
    char path[PATHLEN], dir[PATHLEN], pattern[MAX_PATH * 3], name[MAX_PATH * 3], full[PATHLEN];
    WCHAR w[PATHLEN];
    WIN32_FIND_DATAW fd;
    HANDLE find;
    int n = 0;

    if (!resolve( spec, path, sizeof(path) )) return -1;
    if (!strpbrk( base_name( path ), "*?" ))
    {
        if (!file_exists( path )) return 0;
        fn( path, ctx );
        return 1;
    }
    snprintf( pattern, sizeof(pattern), "%s", base_name( path ) );
    snprintf( dir, sizeof(dir), "%.*s", (int)(base_name( path ) - path - 1), path );
    snprintf( full, sizeof(full), "%s\\*", dir );
    wide( full, w, PATHLEN );
    if ((find = FindFirstFileW( w, &fd )) == INVALID_HANDLE_VALUE) return 0;
    do
    {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        utf8( fd.cFileName, name, sizeof(name) );
        if (!match( pattern, name )) continue;
        snprintf( full, sizeof(full), "%s\\%s", dir, name );
        fn( full, ctx );
        n++;
    } while (FindNextFileW( find, &fd ));
    FindClose( find );
    return n;
}

/* --- Running programs ------------------------------------------------------------------------------- */

/* (v01.57) A setup that doesn't end, as #59's: what runs then and which windows it shows, in tricks.log. A setup that is
 * stopped ends with all it started (a job: the page's Stop left msiexec.exe running, and the next try started a second
 * one). */

static BOOL CALLBACK add_window( HWND hwnd, LPARAM param )
{
    WCHAR title[128];
    char text[384];
    DWORD pid = 0;
    RECT r;

    GetWindowThreadProcessId( hwnd, &pid );
    if (pid == (DWORD)param || !IsWindowVisible( hwnd ) || !GetWindowTextW( hwnd, title, 128 )) return TRUE;
    if (!GetWindowRect( hwnd, &r ) || r.right - r.left < 8 || r.bottom - r.top < 8) return TRUE;
    utf8( title, text, sizeof(text) );
    say( "    window of process %lu: \"%s\" %ldx%ld%s", pid, text, r.right - r.left, r.bottom - r.top,
         IsWindowEnabled( hwnd ) ? "" : " (disabled)" );
    return TRUE;
}

static void log_what_runs( DWORD seconds )
{
    PROCESSENTRY32W entry;
    HANDLE snapshot;

    say( "  still running after %lu s; the processes:", seconds );
    if ((snapshot = CreateToolhelp32Snapshot( TH32CS_SNAPPROCESS, 0 )) != INVALID_HANDLE_VALUE)
    {
        entry.dwSize = sizeof(entry);
        if (Process32FirstW( snapshot, &entry )) do
        {
            char name[MAX_PATH * 3];
            utf8( entry.szExeFile, name, sizeof(name) );
            say( "    %lu (started by %lu) %s, %lu threads", entry.th32ProcessID, entry.th32ParentProcessID, name, entry.cntThreads );
        } while (Process32NextW( snapshot, &entry ));
        CloseHandle( snapshot );
    }
    EnumWindows( add_window, GetCurrentProcessId() );
}

static void job_kills( HANDLE job, BOOL kill )
{
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits;

    memset( &limits, 0, sizeof(limits) );
    if (kill) limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject( job, JobObjectExtendedLimitInformation, &limits, sizeof(limits) );
}

/* runs a command line, waits (up to 30 minutes); its exit code, or -1 */
static long run_command( const char *command, const char *folder )
{
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    WCHAR *wcommand, wfolder[PATHLEN];
    DWORD code = 0, n = (DWORD)strlen( command ) + 1, waited = 0, next = 30;
    HANDLE job;

    memset( &si, 0, sizeof(si) );
    si.cb = sizeof(si);
    if (!(wcommand = calloc( n, sizeof(WCHAR) ))) return -1;
    MultiByteToWideChar( CP_UTF8, 0, command, -1, wcommand, n );
    wide( folder, wfolder, PATHLEN );
    say( "  %s", command );
    if ((job = CreateJobObjectW( NULL, NULL ))) job_kills( job, TRUE );
    if (!CreateProcessW( NULL, wcommand, NULL, NULL, FALSE, 0, NULL, folder[0] ? wfolder : NULL, &si, &pi ))
    {
        fail( "could not start it (error %lu): %s", GetLastError(), command );
        free( wcommand );
        if (job) CloseHandle( job );
        return -1;
    }
    free( wcommand );
    if (job && !AssignProcessToJobObject( job, pi.hProcess )) say( "  no job for it (error %lu)", GetLastError() );
    while (waited < 30 * 60 && WaitForSingleObject( pi.hProcess, 5000 ) == WAIT_TIMEOUT)
    {
        if ((waited += 5) < next) continue;
        log_what_runs( waited );
        next *= 2;
    }
    if (WaitForSingleObject( pi.hProcess, 0 ) != WAIT_OBJECT_0)
    {
        fail( "it was still running after 30 minutes: %s", command );
        if (job) CloseHandle( job );  /* (ends it) */
        else TerminateProcess( pi.hProcess, 1 );
        CloseHandle( pi.hThread );
        CloseHandle( pi.hProcess );
        return -1;
    }
    GetExitCodeProcess( pi.hProcess, &code );
    CloseHandle( pi.hThread );
    CloseHandle( pi.hProcess );
    if (job)
    {
        job_kills( job, FALSE );  /* (what it leaves running may go on) */
        CloseHandle( job );
    }
    say( "  exit code %lu", code );
    return (long)code;
}

static int step_run( char *args )
{
    char *file = next_word( &args ), path[PATHLEN], command[4096], sys[PATHLEN], folder[PATHLEN];
    const char *more = rest( args ), *ext;
    WCHAR w[PATHLEN];
    long code;

    if (!file) return fail( "run: no file" );
    if (!resolve( file, path, sizeof(path) )) return 0;
    if (!file_exists( path )) return fail( "run: %s is missing", path );
    ext = strrchr( path, '.' );
    if (ext && !_stricmp( ext, ".msi" ))
    {
        GetSystemDirectoryW( w, PATHLEN );
        utf8( w, sys, sizeof(sys) );
        snprintf( command, sizeof(command), "\"%s\\msiexec.exe\" /i \"%s\"%s%s", sys, path, *more ? " " : "", more );
    }
    else snprintf( command, sizeof(command), "\"%s\"%s%s", path, *more ? " " : "", more );
    snprintf( folder, sizeof(folder), "%.*s", (int)(base_name( path ) - path - 1), path );
    code = run_command( command, folder );
    if (code == -1) return 0;
    if (code != 0 && code != 1638 && code != 1641 && code != 3010)
        return fail( "%s ended with exit code %ld", base_name( path ), code );
    return 1;
}

/* --- Cabinets (cabinet.dll's FDI; a cabinet may sit inside a program, at an offset) ----------------- */

struct fdi_file
{
    HANDLE   h;
    LONGLONG base;  /* where the cabinet starts in the file */
};

static char cab_path[PATHLEN];  /* the cabinet being read, and its offset */
static LONGLONG cab_base;

struct extract_ctx
{
    const char *pattern;
    char        dest[PATHLEN];
    int         count;
    int         error;
};

static FNALLOC( fdi_alloc ) { return malloc( cb ); }
static FNFREE( fdi_free ) { free( pv ); }

static FNOPEN( fdi_open )
{
    struct fdi_file *f;
    HANDLE h;

    (void)pmode;
    h = CreateFileA( pszFile, (oflag & (_O_WRONLY | _O_RDWR)) ? GENERIC_WRITE : GENERIC_READ, FILE_SHARE_READ, NULL,
                     (oflag & _O_CREAT) ? CREATE_ALWAYS : OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL );
    if (h == INVALID_HANDLE_VALUE) return -1;
    if (!(f = malloc( sizeof(*f) ))) { CloseHandle( h ); return -1; }
    f->h = h;
    f->base = !_stricmp( pszFile, cab_path ) ? cab_base : 0;
    if (f->base)
    {
        LARGE_INTEGER at;
        at.QuadPart = f->base;
        SetFilePointerEx( h, at, NULL, FILE_BEGIN );
    }
    return (INT_PTR)f;
}

static FNREAD( fdi_read )
{
    DWORD got = 0;
    if (!ReadFile( ((struct fdi_file *)hf)->h, pv, cb, &got, NULL )) return (UINT)-1;
    return got;
}

static FNWRITE( fdi_write )
{
    DWORD put = 0;
    if (!WriteFile( ((struct fdi_file *)hf)->h, pv, cb, &put, NULL )) return (UINT)-1;
    return put;
}

static FNCLOSE( fdi_close )
{
    struct fdi_file *f = (struct fdi_file *)hf;
    CloseHandle( f->h );
    free( f );
    return 0;
}

static FNSEEK( fdi_seek )
{
    struct fdi_file *f = (struct fdi_file *)hf;
    LARGE_INTEGER to, now;

    to.QuadPart = dist;
    if (seektype == SEEK_SET) to.QuadPart += f->base;
    if (!SetFilePointerEx( f->h, to, &now, seektype == SEEK_SET ? FILE_BEGIN : seektype == SEEK_CUR ? FILE_CURRENT : FILE_END ))
        return -1;
    return (long)(now.QuadPart - f->base);
}

/* where an extracted file goes: dest\<its name, lower case, without folders> */
static HANDLE open_output( struct extract_ctx *ctx, const char *name, char *out, size_t n )
{
    char lname[MAX_PATH * 3];
    WCHAR w[PATHLEN];
    HANDLE h;

    snprintf( lname, sizeof(lname), "%s", base_name( name ) );
    lower( lname );
    make_dirs( ctx->dest );
    snprintf( out, n, "%s\\%s", ctx->dest, lname );
    wide( out, w, PATHLEN );
    SetFileAttributesW( w, FILE_ATTRIBUTE_NORMAL );
    h = CreateFileW( w, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL );
    if (h == INVALID_HANDLE_VALUE)
    {
        fail( "could not write %s (error %lu)", out, GetLastError() );
        ctx->error = 1;
    }
    return h;
}

static FNFDINOTIFY( fdi_notify )
{
    struct extract_ctx *ctx = pfdin->pv;

    switch (fdint)
    {
    case fdintCOPY_FILE:
    {
        struct fdi_file *f;
        char out[PATHLEN];
        HANDLE h;

        if (ctx->error) return -1;
        if (!match_any( ctx->pattern, base_name( pfdin->psz1 ) ) && !match_any( ctx->pattern, pfdin->psz1 )) return 0;
        if ((h = open_output( ctx, pfdin->psz1, out, sizeof(out) )) == INVALID_HANDLE_VALUE) return -1;
        if (!(f = malloc( sizeof(*f) ))) { CloseHandle( h ); return -1; }
        f->h = h;
        f->base = 0;
        say( "  %s -> %s", pfdin->psz1, out );
        return (INT_PTR)f;
    }
    case fdintCLOSE_FILE_INFO:
        fdi_close( pfdin->hf );
        ctx->count++;
        return TRUE;
    case fdintNEXT_CABINET:
        return -1;  /* (no cabinet sets) */
    default:
        return 0;
    }
}

/* a cabinet header at off: plausible? (its size, when so) */
static DWORD cab_header( HANDLE h, LONGLONG off, LONGLONG file_size )
{
    unsigned char hdr[36];
    LARGE_INTEGER at;
    DWORD got = 0, size, files;

    at.QuadPart = off;
    if (!SetFilePointerEx( h, at, NULL, FILE_BEGIN ) || !ReadFile( h, hdr, sizeof(hdr), &got, NULL ) || got != sizeof(hdr))
        return 0;
    if (memcmp( hdr, "MSCF", 4 )) return 0;
    size = hdr[8] | hdr[9] << 8 | hdr[10] << 16 | (DWORD)hdr[11] << 24;
    files = hdr[16] | hdr[17] << 8 | hdr[18] << 16 | (DWORD)hdr[19] << 24;
    if (hdr[4] | hdr[5] | hdr[6] | hdr[7] | hdr[12] | hdr[13] | hdr[14] | hdr[15]) return 0;  /* reserved */
    if (hdr[25] != 1 || hdr[24] != 3) return 0;                                              /* version 1.3 */
    if (size < 36 || off + size > file_size || files >= size) return 0;
    return size;
}

static void extract_cabinets( const char *path, struct extract_ctx *ctx )
{
    static unsigned char buffer[1 << 20];
    ERF erf;
    HFDI fdi;
    HANDLE h;
    WCHAR w[PATHLEN];
    LARGE_INTEGER size_li;
    LONGLONG off = 0, file_size;
    char dir[PATHLEN], name[MAX_PATH * 3];
    int cabinets = 0;

    wide( path, w, PATHLEN );
    h = CreateFileW( w, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL );
    if (h == INVALID_HANDLE_VALUE) { fail( "could not read %s", path ); ctx->error = 1; return; }
    GetFileSizeEx( h, &size_li );
    file_size = size_li.QuadPart;
    if (!(fdi = FDICreate( fdi_alloc, fdi_free, fdi_open, fdi_read, fdi_write, fdi_close, fdi_seek, cpuUNKNOWN, &erf )))
    {
        CloseHandle( h );
        fail( "cabinet.dll did not start" );
        ctx->error = 1;
        return;
    }
    snprintf( dir, sizeof(dir), "%.*s", (int)(base_name( path ) - path), path );
    snprintf( name, sizeof(name), "%s", base_name( path ) );
    snprintf( cab_path, sizeof(cab_path), "%s", path );
    while (off < file_size && !ctx->error)
    {
        LARGE_INTEGER at;
        DWORD got = 0, i, cab_size;
        LONGLONG found = -1;

        at.QuadPart = off;
        if (!SetFilePointerEx( h, at, NULL, FILE_BEGIN ) || !ReadFile( h, buffer, sizeof(buffer), &got, NULL ) || got < 4) break;
        for (i = 0; i + 4 <= got; i++)
            if (buffer[i] == 'M' && !memcmp( buffer + i, "MSCF", 4 ) && cab_header( h, off + i, file_size ))
            {
                found = off + i;
                break;
            }
        if (found < 0)
        {
            off += got - 3;  /* (a signature across the edge) */
            if (got < sizeof(buffer)) break;
            continue;
        }
        cab_size = cab_header( h, found, file_size );
        cab_base = found;
        if (FDICopy( fdi, name, dir, 0, fdi_notify, NULL, ctx ))
        {
            cabinets++;
            off = found + cab_size;
        }
        else off = found + 4;  /* (not a cabinet after all) */
    }
    cab_path[0] = 0;
    cab_base = 0;
    FDIDestroy( fdi );
    CloseHandle( h );
    if (!cabinets && !ctx->error) say( "  no cabinet in %s", path );
}

/* --- .zip (stored and deflated entries) ------------------------------------------------------------- */

static voidpf z_alloc( voidpf opaque, uInt items, uInt size ) { (void)opaque; return calloc( items, size ); }
static void z_free( voidpf opaque, voidpf p ) { (void)opaque; free( p ); }

static unsigned int le16( const unsigned char *p ) { return p[0] | p[1] << 8; }
static unsigned int le32( const unsigned char *p ) { return p[0] | p[1] << 8 | p[2] << 16 | (unsigned int)p[3] << 24; }

static int read_at( HANDLE h, LONGLONG off, void *buf, DWORD n )
{
    LARGE_INTEGER at;
    DWORD got = 0;

    at.QuadPart = off;
    return SetFilePointerEx( h, at, NULL, FILE_BEGIN ) && ReadFile( h, buf, n, &got, NULL ) && got == n;
}

static int zip_entry( HANDLE h, struct extract_ctx *ctx, const char *name, unsigned int method, LONGLONG local,
                      unsigned int packed, unsigned int size )
{
    unsigned char lh[30], *in = NULL, *out = NULL;
    char path[PATHLEN];
    HANDLE o;
    DWORD put = 0;
    int ok = 0;

    if (!read_at( h, local, lh, sizeof(lh) ) || le32( lh ) != 0x04034b50) return fail( "%s: a broken .zip entry", name );
    if (method != 0 && method != 8) return fail( "%s: compressed in a way this can't unpack (%u)", name, method );
    if (!(in = malloc( packed ? packed : 1 )) || !(out = malloc( size ? size : 1 ))) goto done;
    if (!read_at( h, local + 30 + le16( lh + 26 ) + le16( lh + 28 ), in, packed )) { fail( "%s: could not read it", name ); goto done; }
    if (method == 0)
    {
        if (packed != size) { fail( "%s: a broken .zip entry", name ); goto done; }
        memcpy( out, in, size );
    }
    else
    {
        z_stream z;
        memset( &z, 0, sizeof(z) );
        z.zalloc = z_alloc;
        z.zfree = z_free;
        if (inflateInit2( &z, -MAX_WBITS ) != Z_OK) { fail( "zlib did not start" ); goto done; }
        z.next_in = in;
        z.avail_in = packed;
        z.next_out = out;
        z.avail_out = size;
        if (inflate( &z, Z_FINISH ) != Z_STREAM_END || z.total_out != size)
        {
            inflateEnd( &z );
            fail( "%s: could not unpack it", name );
            goto done;
        }
        inflateEnd( &z );
    }
    if ((o = open_output( ctx, name, path, sizeof(path) )) == INVALID_HANDLE_VALUE) goto done;
    ok = WriteFile( o, out, size, &put, NULL ) && put == size;
    CloseHandle( o );
    if (!ok) fail( "could not write %s", path );
    else
    {
        say( "  %s -> %s", name, path );
        ctx->count++;
    }
done:
    free( in );
    free( out );
    if (!ok) ctx->error = 1;
    return ok;
}

static void extract_zip( const char *path, struct extract_ctx *ctx )
{
    unsigned char tail[65536 + 22], *cd = NULL;
    WCHAR w[PATHLEN];
    HANDLE h;
    LARGE_INTEGER size_li;
    LONGLONG file_size, start;
    DWORD n, i, entries, cd_size, cd_off, pos;

    wide( path, w, PATHLEN );
    h = CreateFileW( w, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL );
    if (h == INVALID_HANDLE_VALUE) { fail( "could not read %s", path ); ctx->error = 1; return; }
    GetFileSizeEx( h, &size_li );
    file_size = size_li.QuadPart;
    n = (DWORD)(file_size < (LONGLONG)sizeof(tail) ? file_size : (LONGLONG)sizeof(tail));
    start = file_size - n;
    if (n < 22 || !read_at( h, start, tail, n )) goto broken;
    for (i = n - 22 + 1; i-- > 0;)
        if (le32( tail + i ) == 0x06054b50) break;
    if (i == (DWORD)-1) goto broken;
    entries = le16( tail + i + 10 );
    cd_size = le32( tail + i + 12 );
    cd_off = le32( tail + i + 16 );
    if ((LONGLONG)cd_off + cd_size > file_size || !(cd = malloc( cd_size ? cd_size : 1 )) || !read_at( h, cd_off, cd, cd_size )) goto broken;
    for (pos = 0; entries-- && pos + 46 <= cd_size && !ctx->error;)
    {
        unsigned int name_len = le16( cd + pos + 28 ), extra = le16( cd + pos + 30 ), comment = le16( cd + pos + 32 );
        char name[1024];

        if (le32( cd + pos ) != 0x02014b50 || pos + 46 + name_len > cd_size) goto broken;
        snprintf( name, sizeof(name), "%.*s", (int)(name_len < sizeof(name) ? name_len : sizeof(name) - 1), (char *)cd + pos + 46 );
        if (name[0] && name[strlen( name ) - 1] != '/' && (match_any( ctx->pattern, base_name( name ) ) || match_any( ctx->pattern, name )))
            zip_entry( h, ctx, name, le16( cd + pos + 10 ), le32( cd + pos + 42 ), le32( cd + pos + 20 ), le32( cd + pos + 24 ) );
        pos += 46 + name_len + extra + comment;
    }
    free( cd );
    CloseHandle( h );
    return;
broken:
    free( cd );
    CloseHandle( h );
    fail( "%s is not a .zip this can read", path );
    ctx->error = 1;
}

static void extract_one( const char *path, void *arg )
{
    struct extract_ctx *ctx = arg;
    unsigned char head[4] = {0};
    WCHAR w[PATHLEN];
    HANDLE h;
    DWORD got = 0;

    if (ctx->error) return;
    say( "  from %s", path );
    wide( path, w, PATHLEN );
    h = CreateFileW( w, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL );
    if (h != INVALID_HANDLE_VALUE)
    {
        ReadFile( h, head, 4, &got, NULL );
        CloseHandle( h );
    }
    if (got == 4 && !memcmp( head, "PK\3\4", 4 )) extract_zip( path, ctx );
    else extract_cabinets( path, ctx );
}

static int step_extract( char *args )
{
    char *archive = next_word( &args ), *pattern = next_word( &args ), *to = next_word( &args );
    struct extract_ctx ctx;
    int archives;

    if (!archive || !pattern || !to) return fail( "extract: wants <archive> <pattern> <to>" );
    memset( &ctx, 0, sizeof(ctx) );
    ctx.pattern = pattern;
    if (!resolve( to, ctx.dest, sizeof(ctx.dest) )) return 0;
    archives = for_each_match( archive, extract_one, &ctx );
    if (archives < 0 || ctx.error) return 0;
    if (!archives) return fail( "extract: %s is missing", archive );
    if (!ctx.count) return fail( "extract: nothing called %s in %s", pattern, archive );
    say( "  %d file%s", ctx.count, ctx.count == 1 ? "" : "s" );
    return 1;
}

/* --- Copies, fonts, overrides, registrations --------------------------------------------------------- */

static int step_copy( char *args )
{
    char *from = next_word( &args ), *to = next_word( &args ), src[PATHLEN], dst[PATHLEN], dir[PATHLEN];
    WCHAR wsrc[PATHLEN], wdst[PATHLEN];

    if (!from || !to) return fail( "copy: wants <from> <to>" );
    if (!resolve( from, src, sizeof(src) ) || !resolve( to, dst, sizeof(dst) )) return 0;
    if (!file_exists( src )) return fail( "copy: %s is missing", src );
    if (dir_exists( dst ) || !strchr( to, '/' ))
    {
        size_t len = strlen( dst );
        snprintf( dst + len, sizeof(dst) - len, "\\%s", base_name( src ) );
    }
    snprintf( dir, sizeof(dir), "%.*s", (int)(base_name( dst ) - dst - 1), dst );
    make_dirs( dir );
    wide( src, wsrc, PATHLEN );
    wide( dst, wdst, PATHLEN );
    SetFileAttributesW( wdst, FILE_ATTRIBUTE_NORMAL );
    if (!CopyFileW( wsrc, wdst, FALSE )) return fail( "could not copy %s to %s (error %lu)", src, dst, GetLastError() );
    say( "  %s -> %s", src, dst );
    return 1;
}

static int set_string( HKEY root, const WCHAR *key, REGSAM view, const char *name, const char *value )
{
    WCHAR wname[512], wvalue[512];
    HKEY k;
    LONG r;

    wide( name, wname, 512 );
    wide( value, wvalue, 512 );
    if ((r = RegCreateKeyExW( root, key, 0, NULL, 0, KEY_SET_VALUE | view, NULL, &k, NULL ))) return (int)r;
    r = RegSetValueExW( k, wname, 0, REG_SZ, (const BYTE *)wvalue, (DWORD)((wcslen( wvalue ) + 1) * sizeof(WCHAR)) );
    RegCloseKey( k );
    return (int)r;
}

static int step_font( char *args )
{
    static const WCHAR *const keys[] = { L"Software\\Microsoft\\Windows NT\\CurrentVersion\\Fonts",
                                         L"Software\\Microsoft\\Windows\\CurrentVersion\\Fonts" };
    static const REGSAM views[] = { KEY_WOW64_64KEY, KEY_WOW64_32KEY };
    char *file = next_word( &args ), *name = rest( args ), path[PATHLEN], value[512];
    int i, j, r;

    if (!file || !*name) return fail( "font: wants <file> <name>" );
    snprintf( value, sizeof(value), "fonts/%s", file );
    if (!resolve( value, path, sizeof(path) )) return 0;
    if (!file_exists( path )) return fail( "font: %s is missing", path );
    snprintf( value, sizeof(value), "%s (TrueType)", name );
    for (i = 0; i < 2; i++)
        for (j = 0; j < 2; j++)
            if ((r = set_string( HKEY_LOCAL_MACHINE, keys[i], views[j], value, file )))
                return fail( "font: the registry said no (%d)", r );
    say( "  %s = %s", value, file );
    return 1;
}

static int step_override( char *args )
{
    char *mode = next_word( &args ), *dll;
    int r, n = 0;

    if (!mode) return fail( "override: wants <mode> <dll> ..." );
    if (!_stricmp( mode, "disabled" )) mode = "";
    while ((dll = next_word( &args )))
    {
        if ((r = set_string( HKEY_CURRENT_USER, L"Software\\Wine\\DllOverrides", 0, dll, mode )))
            return fail( "override: the registry said no (%d)", r );
        n++;
    }
    say( "  %d DLL%s: %s", n, n == 1 ? "" : "s", mode[0] ? mode : "disabled" );
    return 1;
}

struct regsvr_ctx
{
    char command[8192];
    int  count;
};

static void add_dll( const char *path, void *arg )
{
    struct regsvr_ctx *ctx = arg;
    size_t len = strlen( ctx->command );
    snprintf( ctx->command + len, sizeof(ctx->command) - len, " \"%s\"", path );
    ctx->count++;
}

static int step_regsvr32( char *args )
{
    char *spec, folder[64] = "", first[64], dir[PATHLEN];
    struct regsvr_ctx ctx;
    long code;

    memset( &ctx, 0, sizeof(ctx) );
    while ((spec = next_word( &args )))
    {
        snprintf( first, sizeof(first), "%.*s", (int)strcspn( spec, "/" ), spec );
        lower( first );
        if (strcmp( first, "system32" ) && strcmp( first, "syswow64" )) return fail( "regsvr32: only system32 or syswow64" );
        if (!folder[0])
        {
            snprintf( folder, sizeof(folder), "%s", first );
            if (!resolve( folder, dir, sizeof(dir) )) return 0;
            snprintf( ctx.command, sizeof(ctx.command), "\"%s\\regsvr32.exe\" /s", dir );
        }
        else if (strcmp( first, folder )) return fail( "regsvr32: one folder per step" );
        if (for_each_match( spec, add_dll, &ctx ) < 0) return 0;
    }
    if (!folder[0]) return fail( "regsvr32: wants <folder>/<pattern> ..." );
    if (!ctx.count) return fail( "regsvr32: none of those DLLs is there" );
    code = run_command( ctx.command, dir );
    if (code == -1) return 0;
    if (code) return fail( "regsvr32 ended with exit code %ld", code );
    return 1;
}

/* --- The job ---------------------------------------------------------------------------------------- */

static int run_step( char *line )
{
    char *word = next_word( &line );

    if (!word) return 1;
    if (!_stricmp( word, "run" )) return step_run( line );
    if (!_stricmp( word, "extract" )) return step_extract( line );
    if (!_stricmp( word, "copy" )) return step_copy( line );
    if (!_stricmp( word, "font" )) return step_font( line );
    if (!_stricmp( word, "override" )) return step_override( line );
    if (!_stricmp( word, "regsvr32" )) return step_regsvr32( line );
    return fail( "a step this tricks.exe doesn't know: %s", word );
}

int WINAPI wWinMain( HINSTANCE instance, HINSTANCE prev, WCHAR *cmdline, int show )
{
    WCHAR **argv, w[PATHLEN];
    char job[PATHLEN], line[4096], title[512] = "", id[128] = "", result[4096];
    char *steps[256];
    int argc, n = 0, i, ok = 1;
    FILE *f;

    (void)instance, (void)prev, (void)cmdline, (void)show;
    argv = CommandLineToArgvW( GetCommandLineW(), &argc );
    if (!argv || argc < 2) return 2;
    utf8( argv[1], job, sizeof(job) );
    snprintf( job_dir, sizeof(job_dir), "%.*s", (int)(base_name( job ) - job - 1), job );
    snprintf( downloads, sizeof(downloads), "%s\\downloads", job_dir );
    snprintf( temp_dir, sizeof(temp_dir), "%s\\temp", job_dir );
    snprintf( line, sizeof(line), "%s\\tricks.log", job_dir );
    wide( line, w, PATHLEN );
    log_file = _wfopen( w, L"ab" );
    say( "tricks.exe started: %s", job );
    wide( job, w, PATHLEN );
    if (!(f = _wfopen( w, L"rb" )))
    {
        say( "no job file %s", job );
        write_text( "result.txt", "failed\nThe job file is missing.\n" );
        return 1;
    }
    while (fgets( line, sizeof(line), f ))
    {
        line[strcspn( line, "\r\n" )] = 0;
        if (!strncmp( line, "id=", 3 )) snprintf( id, sizeof(id), "%s", line + 3 );
        else if (!strncmp( line, "title=", 6 )) snprintf( title, sizeof(title), "%s", line + 6 );
        else if (!strncmp( line, "step=", 5 ) && n < 256) steps[n++] = _strdup( line + 5 );
    }
    fclose( f );
    say( "=== %s (%s): %d steps", title, id, n );
    remove_tree( temp_dir );
    make_dirs( temp_dir );
    for (i = 0; i < n && ok; i++)
    {
        status( "Step %d of %d: %s", i + 1, n, steps[i] );
        say( "step %d: %s", i + 1, steps[i] );
        {
            char copy[4096];
            snprintf( copy, sizeof(copy), "%s", steps[i] );
            ok = run_step( copy );
        }
        if (!ok && !failure[0]) fail( "step %d did not work", i + 1 );
    }
    remove_tree( temp_dir );
    if (ok)
    {
        say( "=== %s: done", id );
        write_text( "result.txt", "ok\n" );
    }
    else
    {
        snprintf( result, sizeof(result), "failed\nStep %d (%s): %s\n", i, steps[i - 1], failure );
        say( "=== %s: FAILED", id );
        write_text( "result.txt", result );
    }
    if (log_file) fclose( log_file );
    return ok ? 0 : 1;
}
