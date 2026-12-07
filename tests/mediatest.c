/* WinePS4's video test: the ways games play their videos and cutscenes (Media Foundation, DirectShow),
 * decoded by winegstreamer on FFmpeg (v01.24).
 *
 *   mediatest.exe            the decode tests (64-bit), then mediatest32.exe's (beside it), then the two
 *                            videos on screen with sound: test.mp4 through MFPlay (Media Foundation),
 *                            test.wmv through DirectShow; then a message box
 *   mediatest32.exe --child  (its own decode tests only, added to the file)
 *
 * The decode tests, each counting what came out:
 *   MF source reader  test.mp4 (H.264 + AAC) and test.wmv (WMV2 + WMA2) to RGB32 pictures and float sound,
 *                     as IMFMediaEngine and MFPlay read them; the 30th picture is saved as C:\mediatest-frame.bmp
 *   H.264 decoder     test.h264 (raw H.264) through Windows' H.264 decoder MFT, in 4 KiB pieces
 *   DirectShow        test.wmv's graph run as fast as it goes, its pictures and sound counted
 * The videos: ..\tests\media beside this program (/app0/tests/media), or Z:\data\WinePS4\media-test.
 * Results: C:\mediatest.txt (also printed), one line per test. Built by tests/build.sh. */
#define COBJMACROS
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <mftransform.h>
#include <mfplay.h>
#include <dshow.h>
#include <qedit.h>
#include <stdio.h>
#include <string.h>

#ifdef _WIN64
static const char bits[] = "64-bit";
#else
static const char bits[] = "32-bit";
#endif

static const GUID clsid_h264_decoder = {0x62ce7e72, 0x4c71, 0x4d20, {0xb1, 0x5d, 0x45, 0x28, 0x31, 0xa8, 0x7d, 0x9d}};
static const GUID clsid_sample_grabber = {0xc1f400a0, 0x3f08, 0x11d3, {0x9f, 0x0b, 0x00, 0x60, 0x08, 0x03, 0x9e, 0x37}};
static const GUID clsid_null_renderer = {0xc1f400a4, 0x3f08, 0x11d3, {0x9f, 0x0b, 0x00, 0x60, 0x08, 0x03, 0x9e, 0x37}};
static const GUID iid_sample_grabber = {0x6b652fff, 0x11fe, 0x4fce, {0x92, 0xad, 0x02, 0x66, 0xb5, 0xd7, 0xc7, 0x8f}};
static const GUID iid_sample_grabber_cb = {0x0579154a, 0x2b53, 0x4994, {0xb0, 0xd0, 0xe7, 0x73, 0x14, 0x8e, 0xff, 0x85}};
static const GUID subtype_h264 = {0x34363248, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
static const GUID subtype_nv12 = {0x3231564e, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
static const GUID subtype_rgb32 = {0x00000016, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
static const GUID subtype_float = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
static const GUID major_video = {0x73646976, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
static const GUID major_audio = {0x73647561, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
static const GUID iid_player_callback = {0x766c8ffb, 0x5fdb, 0x4fea, {0xa2, 0x8d, 0xb9, 0x12, 0x99, 0x6f, 0x51, 0xbd}};

static const char result_file[] = "C:\\mediatest.txt";
static FILE *out;
static int passed, failed;

static void report(BOOL ok, const char *format, ...)
{
    char line[600];
    va_list args;
    int len;

    len = snprintf(line, sizeof(line), "%s %s ", ok ? "OK  " : "FAIL", bits);
    va_start(args, format);
    vsnprintf(line + len, sizeof(line) - len - 1, format, args);
    va_end(args);
    strcat(line, "\n");
    fputs(line, stdout);
    if (out)
    {
        fputs(line, out);
        fflush(out);
    }
    if (ok) passed++;
    else failed++;
}

/* the video's full path, from the folders above */
static BOOL media_path(const char *name, WCHAR *path)
{
    char exe[MAX_PATH], candidate[MAX_PATH * 2], *slash;
    const char *folders[3];
    unsigned int i;

    GetModuleFileNameA(NULL, exe, sizeof(exe));
    if ((slash = strrchr(exe, '\\'))) *slash = 0;
    folders[0] = "%s\\..\\tests\\media\\%s";
    folders[1] = "%s\\media\\%s";
    folders[2] = "Z:\\data\\WinePS4\\media-test\\%s";
    for (i = 0; i < 3; i++)
    {
        char full[MAX_PATH];

        if (i < 2) snprintf(candidate, sizeof(candidate), folders[i], exe, name);
        else snprintf(candidate, sizeof(candidate), folders[i], name);
        if (!GetFullPathNameA(candidate, sizeof(full), full, NULL)) continue;
        if (GetFileAttributesA(full) != INVALID_FILE_ATTRIBUTES)
        {
            MultiByteToWideChar(CP_ACP, 0, full, -1, path, MAX_PATH);
            return TRUE;
        }
    }
    return FALSE;
}

static void pump_messages(void)
{
    MSG msg;

    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE))
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

/* the 30th picture, for a look in Files */
static void save_bmp(const BYTE *data, LONG stride, UINT32 width, UINT32 height)
{
    BITMAPFILEHEADER file = {0};
    BITMAPINFOHEADER info = {0};
    FILE *f;
    UINT32 y;

    if (!(f = fopen("C:\\mediatest-frame.bmp", "wb"))) return;
    file.bfType = 0x4d42;
    file.bfOffBits = sizeof(file) + sizeof(info);
    file.bfSize = file.bfOffBits + width * 4 * height;
    info.biSize = sizeof(info);
    info.biWidth = width;
    info.biHeight = -(LONG)height;  /* (top-down) */
    info.biPlanes = 1;
    info.biBitCount = 32;
    fwrite(&file, sizeof(file), 1, f);
    fwrite(&info, sizeof(info), 1, f);
    for (y = 0; y < height; y++)
        fwrite(data + (stride < 0 ? (LONG)(height - 1 - y) : (LONG)y) * labs(stride), 1, width * 4, f);
    fclose(f);
}

/* Media Foundation's source reader, as IMFMediaEngine, MFPlay and games' own players read videos */
static void test_source_reader(const char *name, unsigned int min_frames, BOOL save_frame)
{
    IMFSourceReader *reader = NULL;
    IMFAttributes *attrs = NULL;
    IMFMediaType *type = NULL;
    BOOL video_end = FALSE, audio_end = FALSE, bright = FALSE;
    unsigned int frames = 0, blocks = 0, loops = 0;
    UINT32 width = 0, height = 0;
    LONGLONG audio_time = 0, last_time = 0;
    DWORD start = GetTickCount();
    UINT64 size;
    WCHAR url[MAX_PATH];
    HRESULT hr;

    if (!media_path(name, url))
    {
        report(FALSE, "MF source reader  %s: not found (tests\\media or Z:\\data\\WinePS4\\media-test)", name);
        return;
    }
    MFCreateAttributes(&attrs, 1);
    IMFAttributes_SetUINT32(attrs, &MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    if (FAILED(hr = MFCreateSourceReaderFromURL(url, attrs, &reader)))
    {
        report(FALSE, "MF source reader  %s: no source (%#lx): no handler for it, or its decoders are off", name, hr);
        IMFAttributes_Release(attrs);
        return;
    }
    IMFAttributes_Release(attrs);

    MFCreateMediaType(&type);
    IMFMediaType_SetGUID(type, &MF_MT_MAJOR_TYPE, &major_video);
    IMFMediaType_SetGUID(type, &MF_MT_SUBTYPE, &subtype_rgb32);
    if (FAILED(hr = IMFSourceReader_SetCurrentMediaType(reader, MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, type)))
    {
        report(FALSE, "MF source reader  %s: no RGB32 pictures (%#lx)", name, hr);
        video_end = TRUE;
    }
    IMFMediaType_Release(type);
    MFCreateMediaType(&type);
    IMFMediaType_SetGUID(type, &MF_MT_MAJOR_TYPE, &major_audio);
    IMFMediaType_SetGUID(type, &MF_MT_SUBTYPE, &subtype_float);
    if (FAILED(hr = IMFSourceReader_SetCurrentMediaType(reader, MF_SOURCE_READER_FIRST_AUDIO_STREAM, NULL, type)))
    {
        report(FALSE, "MF source reader  %s: no float sound (%#lx)", name, hr);
        audio_end = TRUE;
    }
    IMFMediaType_Release(type);
    if (!video_end && SUCCEEDED(IMFSourceReader_GetCurrentMediaType(reader, MF_SOURCE_READER_FIRST_VIDEO_STREAM, &type)))
    {
        if (SUCCEEDED(IMFMediaType_GetUINT64(type, &MF_MT_FRAME_SIZE, &size)))
        {
            width = size >> 32;
            height = (UINT32)size;
        }
        IMFMediaType_Release(type);
    }

    while ((!video_end || !audio_end) && loops++ < 20000 && GetTickCount() - start < 60000)
    {
        DWORD streams[2] = {MF_SOURCE_READER_FIRST_VIDEO_STREAM, MF_SOURCE_READER_FIRST_AUDIO_STREAM};
        unsigned int s;

        for (s = 0; s < 2; s++)
        {
            IMFSample *sample = NULL;
            DWORD index, flags = 0;
            LONGLONG time = 0, duration = 0;

            if (s ? audio_end : video_end) continue;
            hr = IMFSourceReader_ReadSample(reader, streams[s], 0, &index, &flags, &time, &sample);
            if (FAILED(hr) || (flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM)))
            {
                if (FAILED(hr) || (flags & MF_SOURCE_READERF_ERROR))
                    report(FALSE, "MF source reader  %s: %s read failed (%#lx, flags %#lx)", name, s ? "sound" : "picture", hr, flags);
                if (s) audio_end = TRUE;
                else video_end = TRUE;
            }
            if (!sample) continue;
            if (!s)
            {
                if (++frames == 30 && width && height)
                {
                    IMFMediaBuffer *buffer;
                    BYTE *data;
                    DWORD length;

                    if (SUCCEEDED(IMFSample_ConvertToContiguousBuffer(sample, &buffer)))
                    {
                        if (SUCCEEDED(IMFMediaBuffer_Lock(buffer, &data, NULL, &length)))
                        {
                            unsigned int x, sum = 0;
                            const BYTE *row = data + (height / 2) * width * 4;

                            if (length >= width * 4 * height)
                            {
                                for (x = 0; x < width; x++) sum += row[x * 4] + row[x * 4 + 1] + row[x * 4 + 2];
                                bright = sum / (width * 3) > 8;
                                if (save_frame) save_bmp(data, width * 4, width, height);
                            }
                            IMFMediaBuffer_Unlock(buffer);
                        }
                        IMFMediaBuffer_Release(buffer);
                    }
                }
                last_time = time;
            }
            else
            {
                blocks++;
                if (SUCCEEDED(IMFSample_GetSampleDuration(sample, &duration))) audio_time += duration;
            }
            IMFSample_Release(sample);
        }
    }
    IMFSourceReader_Release(reader);

    report(frames >= min_frames && bright && audio_time >= 50000000,
           "MF source reader  %s: %u pictures %ux%u RGB32 (last at %.2f s, middle row %s), sound %.2f s in %u blocks, %lu ms",
           name, frames, width, height, last_time / 1e7, bright ? "not black" : "BLACK", audio_time / 1e7, blocks,
           GetTickCount() - start);
}

static IMFSample *make_sample(DWORD size)
{
    IMFMediaBuffer *buffer;
    IMFSample *sample;

    if (FAILED(MFCreateSample(&sample))) return NULL;
    if (FAILED(MFCreateMemoryBuffer(size, &buffer)))
    {
        IMFSample_Release(sample);
        return NULL;
    }
    IMFSample_AddBuffer(sample, buffer);
    IMFMediaBuffer_Release(buffer);
    return sample;
}

static HRESULT set_nv12_output(IMFTransform *mft, UINT32 *width, UINT32 *height, DWORD *size)
{
    MFT_OUTPUT_STREAM_INFO info;
    IMFMediaType *type;
    GUID subtype;
    UINT64 frame;
    DWORD i;
    HRESULT hr = MF_E_INVALIDMEDIATYPE;

    for (i = 0; SUCCEEDED(IMFTransform_GetOutputAvailableType(mft, 0, i, &type)); i++)
    {
        if (SUCCEEDED(IMFMediaType_GetGUID(type, &MF_MT_SUBTYPE, &subtype)) && IsEqualGUID(&subtype, &subtype_nv12))
        {
            hr = IMFTransform_SetOutputType(mft, 0, type, 0);
            if (SUCCEEDED(IMFMediaType_GetUINT64(type, &MF_MT_FRAME_SIZE, &frame)))
            {
                *width = frame >> 32;
                *height = (UINT32)frame;
            }
            IMFMediaType_Release(type);
            break;
        }
        IMFMediaType_Release(type);
    }
    if (SUCCEEDED(hr) && SUCCEEDED(IMFTransform_GetOutputStreamInfo(mft, 0, &info))) *size = info.cbSize;
    return hr;
}

/* everything the decoder has ready; FALSE on an error */
static BOOL h264_drain(IMFTransform *mft, unsigned int *frames, unsigned int *changes, UINT32 *width, UINT32 *height,
                       DWORD *size, HRESULT *error)
{
    for (;;)
    {
        MFT_OUTPUT_DATA_BUFFER output = {0};
        DWORD status = 0;
        HRESULT hr;

        output.pSample = make_sample(*size ? *size : 1920 * 1088 * 2);
        hr = IMFTransform_ProcessOutput(mft, 0, 1, &output, &status);
        if (output.pEvents) IMFCollection_Release(output.pEvents);
        if (output.pSample) IMFSample_Release(output.pSample);
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) return TRUE;
        if (hr == MF_E_TRANSFORM_STREAM_CHANGE)
        {
            (*changes)++;
            if (FAILED(hr = set_nv12_output(mft, width, height, size)) || *changes > 4)
            {
                *error = hr;
                return FALSE;
            }
            continue;
        }
        if (FAILED(hr))
        {
            *error = hr;
            return FALSE;
        }
        (*frames)++;
    }
}

/* Windows' H.264 decoder MFT, fed a raw H.264 stream in pieces, as games with their own containers do */
static void test_h264_decoder(void)
{
    unsigned int frames = 0, changes = 0;
    UINT32 width = 0, height = 0;
    DWORD start = GetTickCount(), size = 0, got;
    IMFTransform *mft = NULL;
    IMFMediaType *type;
    HRESULT hr, error = S_OK;
    WCHAR path[MAX_PATH];
    HANDLE file;
    BYTE chunk[4096];
    BOOL ok = TRUE;

    if (!media_path("test.h264", path))
    {
        report(FALSE, "H.264 decoder     test.h264: not found");
        return;
    }
    if (FAILED(hr = CoCreateInstance(&clsid_h264_decoder, NULL, CLSCTX_INPROC_SERVER, &IID_IMFTransform, (void **)&mft)))
    {
        report(FALSE, "H.264 decoder     not created (%#lx): not registered, or its decoders are off", hr);
        return;
    }
    MFCreateMediaType(&type);
    IMFMediaType_SetGUID(type, &MF_MT_MAJOR_TYPE, &major_video);
    IMFMediaType_SetGUID(type, &MF_MT_SUBTYPE, &subtype_h264);
    hr = IMFTransform_SetInputType(mft, 0, type, 0);
    IMFMediaType_Release(type);
    if (FAILED(hr) || FAILED(hr = set_nv12_output(mft, &width, &height, &size)))
    {
        report(FALSE, "H.264 decoder     types refused (%#lx)", hr);
        IMFTransform_Release(mft);
        return;
    }
    IMFTransform_ProcessMessage(mft, MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    while (ok && ReadFile(file, chunk, sizeof(chunk), &got, NULL) && got)
    {
        IMFSample *sample = make_sample(got);
        IMFMediaBuffer *buffer;
        BYTE *data;

        IMFSample_GetBufferByIndex(sample, 0, &buffer);
        IMFMediaBuffer_Lock(buffer, &data, NULL, NULL);
        memcpy(data, chunk, got);
        IMFMediaBuffer_Unlock(buffer);
        IMFMediaBuffer_SetCurrentLength(buffer, got);
        IMFMediaBuffer_Release(buffer);
        while ((hr = IMFTransform_ProcessInput(mft, 0, sample, 0)) == MF_E_NOTACCEPTING)
            if (!(ok = h264_drain(mft, &frames, &changes, &width, &height, &size, &error))) break;
        if (FAILED(hr) && hr != MF_E_NOTACCEPTING)
        {
            error = hr;
            ok = FALSE;
        }
        IMFSample_Release(sample);
        if (ok) ok = h264_drain(mft, &frames, &changes, &width, &height, &size, &error);
    }
    CloseHandle(file);
    IMFTransform_ProcessMessage(mft, MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
    IMFTransform_ProcessMessage(mft, MFT_MESSAGE_COMMAND_DRAIN, 0);
    if (ok) ok = h264_drain(mft, &frames, &changes, &width, &height, &size, &error);
    IMFTransform_Release(mft);
    report(ok && frames >= 200, "H.264 decoder     test.h264: %u pictures %ux%u NV12, %u format changes, %lu ms%s",
           frames, width, height, changes, GetTickCount() - start, ok ? "" : " (stopped by an error)");
    if (!ok) report(FALSE, "H.264 decoder     error %#lx", error);
}

/* DirectShow: a sample grabber's callback counts what reaches it */
struct grabber_cb
{
    ISampleGrabberCB iface;
    LONG count;
    LONGLONG bytes;
};

static HRESULT WINAPI cb_QueryInterface(ISampleGrabberCB *iface, REFIID iid, void **out)
{
    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &iid_sample_grabber_cb))
    {
        *out = iface;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI cb_AddRef(ISampleGrabberCB *iface) { return 2; }
static ULONG WINAPI cb_Release(ISampleGrabberCB *iface) { return 1; }

static HRESULT WINAPI cb_SampleCB(ISampleGrabberCB *iface, double time, IMediaSample *sample)
{
    struct grabber_cb *cb = CONTAINING_RECORD(iface, struct grabber_cb, iface);

    InterlockedIncrement(&cb->count);
    cb->bytes += IMediaSample_GetActualDataLength(sample);
    return S_OK;
}

static HRESULT WINAPI cb_BufferCB(ISampleGrabberCB *iface, double time, BYTE *data, LONG size) { return S_OK; }

static ISampleGrabberCBVtbl cb_vtbl = {cb_QueryInterface, cb_AddRef, cb_Release, cb_SampleCB, cb_BufferCB};

static IPin *find_pin(IBaseFilter *filter, PIN_DIRECTION want, BOOL connected)
{
    IEnumPins *pins;
    IPin *pin, *other;
    PIN_DIRECTION dir;

    if (FAILED(IBaseFilter_EnumPins(filter, &pins))) return NULL;
    while (IEnumPins_Next(pins, 1, &pin, NULL) == S_OK)
    {
        if (SUCCEEDED(IPin_QueryDirection(pin, &dir)) && dir == want)
        {
            BOOL is_connected = SUCCEEDED(IPin_ConnectedTo(pin, &other));

            if (is_connected) IPin_Release(other);
            if (is_connected == connected)
            {
                IEnumPins_Release(pins);
                return pin;
            }
        }
        IPin_Release(pin);
    }
    IEnumPins_Release(pins);
    return NULL;
}

/* a sample grabber for pictures (RGB32) or sound (PCM), counting into cb, with a null renderer after it */
static IBaseFilter *add_grabber(IGraphBuilder *graph, BOOL video, struct grabber_cb *cb, IBaseFilter **null)
{
    IBaseFilter *grabber = NULL;
    ISampleGrabber *grab;
    AM_MEDIA_TYPE mt = {0};

    *null = NULL;
    CoCreateInstance(&clsid_sample_grabber, NULL, CLSCTX_INPROC_SERVER, &IID_IBaseFilter, (void **)&grabber);
    CoCreateInstance(&clsid_null_renderer, NULL, CLSCTX_INPROC_SERVER, &IID_IBaseFilter, (void **)null);
    if (!grabber || !*null)
    {
        if (grabber) IBaseFilter_Release(grabber);
        if (*null) IBaseFilter_Release(*null);
        *null = NULL;
        return NULL;
    }
    IBaseFilter_QueryInterface(grabber, &iid_sample_grabber, (void **)&grab);
    mt.majortype = video ? MEDIATYPE_Video : MEDIATYPE_Audio;
    mt.subtype = video ? MEDIASUBTYPE_RGB32 : MEDIASUBTYPE_PCM;
    ISampleGrabber_SetMediaType(grab, &mt);
    ISampleGrabber_SetCallback(grab, &cb->iface, 0);
    ISampleGrabber_Release(grab);
    IGraphBuilder_AddFilter(graph, grabber, video ? L"video grabber" : L"audio grabber");
    IGraphBuilder_AddFilter(graph, *null, video ? L"video null" : L"audio null");
    return grabber;
}

/* from pin through whatever DirectShow puts between (splitter, decoders, converters) to a new grabber */
static HRESULT connect_grabber(IGraphBuilder *graph, IPin *from, BOOL video, struct grabber_cb *cb)
{
    IBaseFilter *grabber, *null;
    IPin *in, *out_pin;
    HRESULT hr = E_FAIL;

    if (!(grabber = add_grabber(graph, video, cb, &null))) return E_NOINTERFACE;
    if ((in = find_pin(grabber, PINDIR_INPUT, FALSE)))
    {
        hr = IGraphBuilder_Connect(graph, from, in);
        IPin_Release(in);
    }
    if (SUCCEEDED(hr) && (out_pin = find_pin(grabber, PINDIR_OUTPUT, FALSE)))
    {
        if ((in = find_pin(null, PINDIR_INPUT, FALSE)))
        {
            IGraphBuilder_Connect(graph, out_pin, in);
            IPin_Release(in);
        }
        IPin_Release(out_pin);
    }
    if (FAILED(hr))
    {
        IGraphBuilder_RemoveFilter(graph, grabber);
        IGraphBuilder_RemoveFilter(graph, null);
    }
    IBaseFilter_Release(grabber);
    IBaseFilter_Release(null);
    return hr;
}

/* an output pin no one took whose first type is sound (the splitter's, once the pictures are connected) */
static IPin *find_audio_pin(IGraphBuilder *graph)
{
    IEnumFilters *list;
    IBaseFilter *filter;
    IPin *found = NULL;

    IGraphBuilder_EnumFilters(graph, &list);
    while (!found && IEnumFilters_Next(list, 1, &filter, NULL) == S_OK)
    {
        IEnumPins *pins;
        IPin *pin, *other;
        PIN_DIRECTION dir;

        if (SUCCEEDED(IBaseFilter_EnumPins(filter, &pins)))
        {
            while (!found && IEnumPins_Next(pins, 1, &pin, NULL) == S_OK)
            {
                IEnumMediaTypes *types;
                AM_MEDIA_TYPE *mt;

                if (SUCCEEDED(IPin_QueryDirection(pin, &dir)) && dir == PINDIR_OUTPUT && FAILED(IPin_ConnectedTo(pin, &other))
                        && SUCCEEDED(IPin_EnumMediaTypes(pin, &types)))
                {
                    if (IEnumMediaTypes_Next(types, 1, &mt, NULL) == S_OK)
                    {
                        if (IsEqualGUID(&mt->majortype, &MEDIATYPE_Audio))
                        {
                            found = pin;
                            IPin_AddRef(found);
                        }
                        if (mt->pbFormat) CoTaskMemFree(mt->pbFormat);
                        CoTaskMemFree(mt);
                    }
                    IEnumMediaTypes_Release(types);
                }
                IPin_Release(pin);
            }
            IEnumPins_Release(pins);
        }
        IBaseFilter_Release(filter);
    }
    IEnumFilters_Release(list);
    return found;
}

/* the file's graph built up to sample grabbers and null renderers (no window, no sound device), run
 * without a clock (as fast as it decodes) */
static void test_directshow(const char *name, unsigned int min_frames)
{
    struct grabber_cb video_cb = {{&cb_vtbl}}, audio_cb = {{&cb_vtbl}};
    IBaseFilter *source = NULL;
    IGraphBuilder *graph = NULL;
    IMediaControl *control;
    IMediaFilter *media_filter;
    IMediaEvent *event;
    IPin *pin;
    DWORD start = GetTickCount();
    WCHAR path[MAX_PATH];
    LONG code = 0;
    HRESULT hr;

    if (!media_path(name, path))
    {
        report(FALSE, "DirectShow        %s: not found", name);
        return;
    }
    if (FAILED(hr = CoCreateInstance(&CLSID_FilterGraph, NULL, CLSCTX_INPROC_SERVER, &IID_IGraphBuilder, (void **)&graph)))
    {
        report(FALSE, "DirectShow        no filter graph (%#lx)", hr);
        return;
    }
    if (FAILED(hr = IGraphBuilder_AddSourceFilter(graph, path, L"source", &source)))
    {
        report(FALSE, "DirectShow        %s: no source filter (%#lx)", name, hr);
        IGraphBuilder_Release(graph);
        return;
    }
    if (!(pin = find_pin(source, PINDIR_OUTPUT, FALSE)))
    {
        report(FALSE, "DirectShow        %s: the source has no output", name);
        IBaseFilter_Release(source);
        IGraphBuilder_Release(graph);
        return;
    }
    hr = connect_grabber(graph, pin, TRUE, &video_cb);
    IPin_Release(pin);
    IBaseFilter_Release(source);
    if (FAILED(hr))
    {
        report(FALSE, "DirectShow        %s: no splitter or decoder gave pictures (%#lx)", name, hr);
        IGraphBuilder_Release(graph);
        return;
    }
    if ((pin = find_audio_pin(graph)))
    {
        if (FAILED(hr = connect_grabber(graph, pin, FALSE, &audio_cb)))
            report(FALSE, "DirectShow        %s: no decoder gave sound (%#lx)", name, hr);
        IPin_Release(pin);
    }

    IGraphBuilder_QueryInterface(graph, &IID_IMediaFilter, (void **)&media_filter);
    IMediaFilter_SetSyncSource(media_filter, NULL);
    IMediaFilter_Release(media_filter);
    IGraphBuilder_QueryInterface(graph, &IID_IMediaControl, (void **)&control);
    IGraphBuilder_QueryInterface(graph, &IID_IMediaEvent, (void **)&event);
    hr = IMediaControl_Run(control);
    if (SUCCEEDED(hr))
    {
        while (GetTickCount() - start < 60000)
        {
            pump_messages();
            if (IMediaEvent_WaitForCompletion(event, 100, &code) != E_ABORT) break;
        }
    }
    IMediaControl_Stop(control);
    IMediaEvent_Release(event);
    IMediaControl_Release(control);
    IGraphBuilder_Release(graph);
    report(SUCCEEDED(hr) && code == EC_COMPLETE && video_cb.count >= (LONG)min_frames && audio_cb.bytes > 0,
           "DirectShow        %s: %ld pictures (RGB32, %lld bytes), %ld sound buffers (%lld bytes), "
           "run %#lx, end event %ld, %lu ms", name, video_cb.count, video_cb.bytes, audio_cb.count, audio_cb.bytes,
           hr, code, GetTickCount() - start);
}

/* the videos on screen */
static LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    if (msg == WM_PAINT)
    {
        PAINTSTRUCT ps;
        BeginPaint(hwnd, &ps);
        EndPaint(hwnd, &ps);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

struct player_cb
{
    IMFPMediaPlayerCallback iface;
    BOOL playing, ended, error;
    HRESULT hr;
};

static HRESULT WINAPI player_QueryInterface(IMFPMediaPlayerCallback *iface, REFIID iid, void **out)
{
    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &iid_player_callback))
    {
        *out = iface;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI player_AddRef(IMFPMediaPlayerCallback *iface) { return 2; }
static ULONG WINAPI player_Release(IMFPMediaPlayerCallback *iface) { return 1; }

static void WINAPI player_OnMediaPlayerEvent(IMFPMediaPlayerCallback *iface, MFP_EVENT_HEADER *header)
{
    struct player_cb *cb = CONTAINING_RECORD(iface, struct player_cb, iface);

    if (FAILED(header->hrEvent))
    {
        cb->error = TRUE;
        cb->hr = header->hrEvent;
    }
    if (header->eEventType == MFP_EVENT_TYPE_PLAY && SUCCEEDED(header->hrEvent)) cb->playing = TRUE;
    if (header->eEventType == MFP_EVENT_TYPE_PLAYBACK_ENDED) cb->ended = TRUE;
    if (header->eEventType == MFP_EVENT_TYPE_ERROR) cb->error = TRUE;
}

static IMFPMediaPlayerCallbackVtbl player_vtbl = {player_QueryInterface, player_AddRef, player_Release, player_OnMediaPlayerEvent};

static HWND make_window(const WCHAR *title)
{
    WNDCLASSW wc = {0};

    wc.lpfnWndProc = window_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hbrBackground = GetStockObject(BLACK_BRUSH);
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.lpszClassName = L"mediatest";
    RegisterClassW(&wc);
    return CreateWindowW(L"mediatest", title, WS_OVERLAPPEDWINDOW | WS_VISIBLE, 80, 60, 1280 + 16, 720 + 39, NULL,
                         NULL, wc.hInstance, NULL);
}

static void play_mfplay(const char *name)
{
    struct player_cb cb = {{&player_vtbl}};
    IMFPMediaPlayer *player = NULL;
    MFP_MEDIAPLAYER_STATE state = 0;
    DWORD start = GetTickCount(), played_at = 0;
    WCHAR url[MAX_PATH];
    HWND hwnd;
    HRESULT hr;

    if (!media_path(name, url))
    {
        report(FALSE, "MFPlay on screen  %s: not found", name);
        return;
    }
    hwnd = make_window(L"Video test: test.mp4 through Media Foundation (MFPlay)");
    if (FAILED(hr = MFPCreateMediaPlayer(url, TRUE, 0, &cb.iface, hwnd, &player)))
    {
        report(FALSE, "MFPlay on screen  %s: no player (%#lx)", name, hr);
        DestroyWindow(hwnd);
        return;
    }
    while (!cb.ended && !cb.error && GetTickCount() - start < 30000)
    {
        pump_messages();
        if (cb.playing && !played_at) played_at = GetTickCount();
        if (cb.playing && SUCCEEDED(IMFPMediaPlayer_GetState(player, &state)) && state == MFP_MEDIAPLAYER_STATE_STOPPED)
            break;
        Sleep(10);
    }
    IMFPMediaPlayer_Shutdown(player);
    IMFPMediaPlayer_Release(player);
    DestroyWindow(hwnd);
    pump_messages();
    report(cb.playing && cb.ended && !cb.error, "MFPlay on screen  %s: %s%s, played %.1f s (the video is 8 s)%s", name,
           cb.playing ? "played" : "never played", cb.ended ? " to the end" : "", played_at ? (GetTickCount() - played_at) / 1000.0 : 0.0,
           cb.error ? " (error event)" : "");
    if (cb.error) report(FALSE, "MFPlay on screen  error %#lx", cb.hr);
}

static void play_directshow(const char *name)
{
    IGraphBuilder *graph = NULL;
    IMediaControl *control;
    IMediaEvent *event;
    IVideoWindow *window;
    DWORD start = GetTickCount();
    WCHAR path[MAX_PATH];
    LONG code = 0;
    HRESULT hr;

    if (!media_path(name, path))
    {
        report(FALSE, "DirectShow screen %s: not found", name);
        return;
    }
    CoCreateInstance(&CLSID_FilterGraph, NULL, CLSCTX_INPROC_SERVER, &IID_IGraphBuilder, (void **)&graph);
    if (!graph || FAILED(hr = IGraphBuilder_RenderFile(graph, path, NULL)))
    {
        report(FALSE, "DirectShow screen %s: RenderFile failed", name);
        if (graph) IGraphBuilder_Release(graph);
        return;
    }
    if (SUCCEEDED(IGraphBuilder_QueryInterface(graph, &IID_IVideoWindow, (void **)&window)))
    {
        BSTR caption = SysAllocString(L"Video test: test.wmv through DirectShow");
        IVideoWindow_put_Caption(window, caption);
        SysFreeString(caption);
        IVideoWindow_SetWindowPosition(window, 80, 60, 1280, 720);
        IVideoWindow_Release(window);
    }
    IGraphBuilder_QueryInterface(graph, &IID_IMediaControl, (void **)&control);
    IGraphBuilder_QueryInterface(graph, &IID_IMediaEvent, (void **)&event);
    start = GetTickCount();
    if (SUCCEEDED(hr = IMediaControl_Run(control)))
        while (GetTickCount() - start < 30000)
        {
            pump_messages();
            if (IMediaEvent_WaitForCompletion(event, 50, &code) != E_ABORT) break;
        }
    IMediaControl_Stop(control);
    IMediaEvent_Release(event);
    IMediaControl_Release(control);
    IGraphBuilder_Release(graph);
    report(SUCCEEDED(hr) && code == EC_COMPLETE, "DirectShow screen %s: run %#lx, end event %ld, played %.1f s (the video is 8 s)",
           name, hr, code, (GetTickCount() - start) / 1000.0);
}

/* mediatest32.exe beside this program, waited for (three minutes at most) */
static void run_twin(void)
{
    char path[MAX_PATH], *slash, command[MAX_PATH + 32];
    STARTUPINFOA si = {sizeof(si)};
    PROCESS_INFORMATION pi;

    GetModuleFileNameA(NULL, path, sizeof(path));
    if ((slash = strrchr(path, '\\'))) slash[1] = 0;
    strcat(path, "mediatest32.exe");
    snprintf(command, sizeof(command), "\"%s\" --child", path);
    if (out) fclose(out);
    out = NULL;
    if (!CreateProcessA(path, command, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
    {
        out = fopen(result_file, "a");
        report(FALSE, "32-bit test not started (%s, error %lu)", path, GetLastError());
        return;
    }
    if (WaitForSingleObject(pi.hProcess, 180000) != WAIT_OBJECT_0)
    {
        out = fopen(result_file, "a");
        report(FALSE, "32-bit test: no end after 3 minutes");
    }
    else out = fopen(result_file, "a");
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
}

int main(int argc, char **argv)
{
    BOOL child = argc > 1 && !strcmp(argv[1], "--child");
    char text[6144];
    size_t len;

    if (!child)
    {
        SYSTEMTIME now;
        GetLocalTime(&now);
        if ((out = fopen(result_file, "w")))
        {
            fprintf(out, "WinePS4 video test, %04u-%02u-%02u %02u:%02u\n", now.wYear, now.wMonth, now.wDay, now.wHour,
                    now.wMinute);
            fclose(out);
        }
    }
    out = fopen(result_file, "a");
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    MFStartup(MF_VERSION, MFSTARTUP_FULL);

    test_source_reader("test.mp4", 200, !child);
    test_source_reader("test.wmv", 200, FALSE);
    test_h264_decoder();
    test_directshow("test.wmv", 200);
    if (!child)
    {
        run_twin();
        play_mfplay("test.mp4");
        play_directshow("test.wmv");
    }

    MFShutdown();
    CoUninitialize();
    if (out) fclose(out);
    if (child) return failed ? 1 : 0;

    text[0] = 0;
    if ((out = fopen(result_file, "r")))
    {
        len = fread(text, 1, sizeof(text) - 1, out);
        text[len] = 0;
        fclose(out);
    }
    strncat(text, "\n(saved in C:\\mediatest.txt; the 30th picture of test.mp4 in C:\\mediatest-frame.bmp)",
            sizeof(text) - strlen(text) - 1);
    MessageBoxA(NULL, text, strstr(text, "FAIL") ? "Video test: something failed" : "Video test: all passed",
                MB_OK | (strstr(text, "FAIL") ? MB_ICONWARNING : MB_ICONINFORMATION));
    return strstr(text, "FAIL") ? 1 : 0;
}
