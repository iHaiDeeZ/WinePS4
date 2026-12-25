/* videobench.c: a video read whole through Media Foundation's source reader: what a picture costs, and the pictures' sum
 * (the same whatever way they came). videobench <file> <native|nv12|yuy2|rgb32>
 * Build: x86_64-w64-mingw32-gcc -O2 -o videobench.exe videobench.c -lmfplat -lmfreadwrite -lmfuuid -lole32 -luuid */
#define COBJMACROS
#include <windows.h>
#include <initguid.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <tlhelp32.h>
#include <stdio.h>

static double cpu( HANDLE thread )
{
    FILETIME c, x, k, u;
    if (!thread)  /* all of the process's Windows threads (not the decoder's own) */
    {
        HANDLE snap = CreateToolhelp32Snapshot( TH32CS_SNAPTHREAD, 0 ), h;
        THREADENTRY32 e = { sizeof(e) };
        double sum = 0;
        int ok;
        for (ok = Thread32First( snap, &e ); ok; ok = Thread32Next( snap, &e ))
        {
            if (e.th32OwnerProcessID != GetCurrentProcessId() || !(h = OpenThread( THREAD_ALL_ACCESS, FALSE, e.th32ThreadID ))) continue;
            sum += cpu( h );
            CloseHandle( h );
        }
        CloseHandle( snap );
        return sum;
    }
    GetThreadTimes( thread, &c, &x, &k, &u );
    return (k.dwLowDateTime + (double)u.dwLowDateTime) / 1e4;
}

int main( int argc, char **argv )
{
    WCHAR name[MAX_PATH];
    IMFSourceReader *reader;
    IMFMediaType *type;
    ULONGLONG sum = 1469598103934665603ull;
    double c0, w0, used = 0;
    int n = 0;
    HRESULT hr;

    MultiByteToWideChar( CP_ACP, 0, argv[1], -1, name, MAX_PATH );
    CoInitializeEx( NULL, COINIT_MULTITHREADED );
    MFStartup( MF_VERSION, MFSTARTUP_FULL );
    if ((hr = MFCreateSourceReaderFromURL( name, NULL, &reader ))) { printf( "no reader %#lx\n", hr ); return 1; }
    IMFSourceReader_SetStreamSelection( reader, MF_SOURCE_READER_ALL_STREAMS, FALSE );
    IMFSourceReader_SetStreamSelection( reader, MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE );
    if (strcmp( argv[2], "native" ))
    {
        MFCreateMediaType( &type );
        IMFMediaType_SetGUID( type, &MF_MT_MAJOR_TYPE, &MFMediaType_Video );
        IMFMediaType_SetGUID( type, &MF_MT_SUBTYPE, !strcmp( argv[2], "nv12" ) ? &MFVideoFormat_NV12 : !strcmp( argv[2], "yuy2" ) ?
                              &MFVideoFormat_YUY2 : &MFVideoFormat_RGB32 );
        if ((hr = IMFSourceReader_SetCurrentMediaType( reader, MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, type ))) { printf( "no type %#lx\n", hr ); return 1; }
    }
    c0 = cpu( NULL );
    w0 = GetTickCount();
    for (;;)
    {
        DWORD flags = 0, len = 0, i;
        LONGLONG time;
        IMFSample *sample = NULL;
        IMFMediaBuffer *buffer;
        BYTE *data;

        if (IMFSourceReader_ReadSample( reader, MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, NULL, &flags, &time, &sample )) break;
        if (sample)
        {
            double a = cpu( GetCurrentThread() );
            IMFSample_GetBufferByIndex( sample, 0, &buffer );
            IMFMediaBuffer_Lock( buffer, &data, NULL, &len );
            for (i = 0; i + 8 <= len; i += 8) sum = (sum ^ *(ULONGLONG *)(data + i)) * 1099511628211ull;
            sum = (sum ^ time) * 1099511628211ull;
            IMFMediaBuffer_Unlock( buffer );
            IMFMediaBuffer_Release( buffer );
            IMFSample_Release( sample );
            used += cpu( GetCurrentThread() ) - a;
            n++;
        }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
    }
    printf( "%-6s %d pictures of %s, sum %016llx: %.3f ms of CPU each besides decoding, %.0f ms in all\n", argv[2], n, "video", sum, (cpu( NULL ) - c0 - used) / n, GetTickCount() - w0 );
    fflush( stdout );
    ExitProcess( 0 );
}
