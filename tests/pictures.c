/* pictures.c: whether winegstreamer's write_video_frame stays inside the buffer it is given (swscale by itself writes up
 * to 32 bytes past a picture whose width is no multiple of 16 to 64), for all widths, source and target formats, and
 * whether a flipped picture is the same rows the other way up. On the PC, in a build folder of Wine:
 *   gcc -O2 -w -Idlls/winegstreamer -I$WINE/dlls/winegstreamer -Iinclude -I$WINE/include -D__WINESRC__ -DWINE_UNIX_LIB \
 *     -DHAVE_FFMPEG=1 -I$FFMPEG/include tests/pictures.c -L$FFMPEG/lib -lavformat -lavcodec -lswscale -lswresample \
 *     -lavutil -lz -lm -latomic -pthread dlls/ntdll/ntdll.so -Wl,-rpath,$PWD/dlls/ntdll */
#include "unix_ffmpeg.c"

#ifndef WRITE
#define WRITE write_video_frame  /* (-DWRITE=write_picture: swscale's own) */
#endif
#define ROOM 4096

static const struct { wg_video_format format; const char *name; } targets[] =
{
    { WG_VIDEO_FORMAT_NV12, "NV12" }, { WG_VIDEO_FORMAT_I420, "I420" }, { WG_VIDEO_FORMAT_YV12, "YV12" },
    { WG_VIDEO_FORMAT_YUY2, "YUY2" }, { WG_VIDEO_FORMAT_UYVY, "UYVY" }, { WG_VIDEO_FORMAT_BGRx, "BGRx" },
    { WG_VIDEO_FORMAT_BGRA, "BGRA" }, { WG_VIDEO_FORMAT_BGR, "BGR" }, { WG_VIDEO_FORMAT_RGB16, "RGB16" },
    { WG_VIDEO_FORMAT_RGB15, "RGB15" },
};
static const enum AVPixelFormat sources[] = { AV_PIX_FMT_YUV420P, AV_PIX_FMT_YUVJ420P, AV_PIX_FMT_YUV422P, AV_PIX_FMT_YUV444P,
                                              AV_PIX_FMT_YUV420P10LE, AV_PIX_FMT_BGR0, AV_PIX_FMT_PAL8 };
static BYTE picture[2100 * 40 * 4 + 2 * ROOM], upright[2100 * 40 * 4 + 2 * ROOM];

static AVFrame *make_frame( enum AVPixelFormat format, int w, int h )
{
    AVFrame *frame = av_frame_alloc();
    unsigned int seed = w * 7 + h;
    int i;

    frame->width = w;
    frame->height = h;
    frame->format = format;
    if (av_frame_get_buffer( frame, 0 )) abort();
    for (i = 0; i < 4 && frame->data[i]; i++)
    {
        size_t k, size = format == AV_PIX_FMT_PAL8 && i ? 1024 : (size_t)frame->linesize[i] * (i ? h / 2 : h);
        for (k = 0; k < size; k++) frame->data[i][k] = (seed = seed * 1103515245 + 12345) >> 17;
        if (format == AV_PIX_FMT_YUV420P10LE) for (k = 1; k < size; k += 2) frame->data[i][k] &= 3;
    }
    return frame;
}

int main(void)
{
    unsigned int s, t, p, y, i;
    int w, h, flip, failed = 0, count = 0;

    av_log_set_level( AV_LOG_QUIET );
    for (s = 0; s < ARRAY_SIZE(sources); s++) for (t = 0; t < ARRAY_SIZE(targets); t++) for (flip = 0; flip < 2; flip++)
    {
        int past = 0, past_width = 0, differ = 0;
        for (w = 16; w <= 2048; w += w < 400 ? 2 : 6) for (h = 18; h <= 34; h += 16)
        {
            struct scaler scaler = { 0 };
            struct video_layout l;
            AVFrame *frame = make_frame( sources[s], w, h );
            UINT32 size;

            if (video_layout_init( &l, targets[t].format, w, h, FALSE ))
            {
                memset( picture, 0xa5, l.size + ROOM );
                if (WRITE( &scaler, frame, targets[t].format, w, h, w, h, flip, FALSE, picture, l.size, &size )) abort();
                for (i = ROOM; i && picture[l.size + i - 1] == 0xa5; i--) ;
                if (i > past) past = i, past_width = w;
                if (flip)
                {
                    WRITE( &scaler, frame, targets[t].format, w, h, w, h, FALSE, FALSE, upright, l.size, &size );
                    for (p = 0, i = 0; p < l.planes; p++) for (y = 0; y < l.rows[p]; y++)
                        i |= !!memcmp( picture + l.offset[p] + y * l.stride[p],
                                       upright + l.offset[p] + (l.rows[p] - 1 - y) * l.stride[p], l.planes == 3 && p ? w / 2 : w );
                    differ += i;
                }
                count++;
            }
            av_frame_free( &frame );
            scaler_free( &scaler );
        }
        if (past || differ)
        {
            printf( "%s to %s%s: up to %d bytes past the end (width %d), %d differ from the upright one\n", av_get_pix_fmt_name( sources[s] ),
                    targets[t].name, flip ? " flipped" : "", past, past_width, differ );
            failed = 1;
        }
    }
    printf( "%d pictures: %s\n", count, failed ? "FAILED" : "ok" );
    return failed;
}
