#!/usr/bin/env bash
# WinePS4's FFmpeg for the full image (wineps4.bin, v01.24), into ~/wineps4-build/ffmpeg-media (app/CMakeLists.txt
# links it; the lite image keeps scripts/build-ffmpeg-img.sh's, which has no video decoders):
#  - the desktop's picture decoders that stb_image can't read (WebP, HEIC, TIFF, JPEG 2000, QOI, DDS, SGI, PCX, ...),
#    as the image-only build;
#  - games' videos (dlls/winegstreamer/unix_ffmpeg.c: Media Foundation, DirectShow and the WM reader): only the
#    decoders games' intro movies and cutscenes use: H.264, MPEG-1/2, MPEG-4 part 2, VC-1, WMV 1-3, Theora; AAC,
#    MP1/2/3, WMA 1/2/Pro, Vorbis, PCM; their containers (MP4/MOV, ASF/WMV, AVI, MPEG PS/TS, Ogg, Matroska/WebM, raw
#    MP3/AAC/H.264, WAV) and parsers; swscale and swresample for the formats programs ask for. Nothing else: the PS4's
#    app memory is tight (every decoder listed is linked in, in every program process).
# scripts/ffmpeg-media.patch: only float transforms up to 131072 points in libavutil's tx (all these decoders use);
# FFmpeg's double/int32 lists and 2^18..2^21 tables were 16 MiB of zero-filled data (bss) in every process.
# Source: FFmpeg 7.1.1 from the RPCS3 port's tree, never changed: a hard-linked copy with the patched files replaced.
# ps4-kit's toolchain (toolchain/bin/ps4-cc). Run in WSL. (no zlib: the PNG decoder is left out, stb reads PNG)
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ORIG="$HOME/rpcs3-build/src/deps/ffmpeg"
SRC="$HOME/wineps4-build/ffmpeg-media-src"
TC="$HOME/ps4-kit/toolchain/bin"
OUT="$HOME/wineps4-build/ffmpeg-media"
B="$HOME/wineps4-build/ffmpeg-media-build"
LOG="$HOME/wineps4-build/ffmpeg-media"
IMAGE_DECODERS=png,apng,bmp,gif,webp,tiff,hevc,mjpeg,jpeg2000,targa,ppm,pgm,pgmyuv,pbm,pam,qoi,sgi,pcx,dds
VIDEO_DECODERS=h264,mpeg1video,mpeg2video,mpeg4,vc1,wmv1,wmv2,wmv3,theora
AUDIO_DECODERS=aac,mp1float,mp2float,mp3float,wmav1,wmav2,wmapro,vorbis,pcm_u8,pcm_s16le,pcm_s16be,pcm_s24le,pcm_s32le,pcm_f32le,pcm_f64le
IMAGE_DEMUXERS=image2,image_png_pipe,image_bmp_pipe,image_gif_pipe,gif,image_webp_pipe,image_tiff_pipe,image_jpeg_pipe,image_j2k_pipe,image_ppm_pipe,image_pgm_pipe,image_pbm_pipe,image_pam_pipe,image_qoi_pipe,image_sgi_pipe,image_pcx_pipe,image_dds_pipe,hevc
MEDIA_DEMUXERS=mov,asf,avi,mpegps,mpegts,mpegvideo,m4v,h264,ogg,matroska,mp3,aac,wav
PARSERS=png,bmp,gif,webp,hevc,mjpeg,jpeg2000,pnm,h264,mpegvideo,mpeg4video,vc1,mpegaudio,aac,vorbis
# the patched tree: hard links to the original, except the files the patch changes (real copies, so the
# original never changes)
rm -rf "$SRC"
cp -al "$ORIG" "$SRC"
for f in $(sed -n 's|^+++ b/||p' "$HERE/ffmpeg-media.patch"); do cp --remove-destination "$ORIG/$f" "$SRC/$f"; done
patch -d "$SRC" -p1 --no-backup-if-mismatch < "$HERE/ffmpeg-media.patch" > "$LOG-patch.log"
rm -rf "$B"
mkdir -p "$B"
cd "$B"
"$SRC/configure" --prefix="$OUT" --enable-cross-compile --target-os=freebsd --arch=x86_64 --cpu=btver2 \
    --cc="$TC/ps4-cc" --cxx="$TC/ps4-c++" --ld="$TC/ps4-cc" --ar=llvm-ar-21 --ranlib=llvm-ranlib-21 --nm=llvm-nm-21 \
    --strip=llvm-strip-21 --pkg-config=false --enable-static --disable-shared --enable-pic --disable-programs \
    --disable-doc --disable-network --disable-autodetect --disable-iconv --x86asmexe=nasm --disable-debug \
    --disable-everything --enable-avcodec --enable-avformat --enable-avutil --enable-swscale --enable-swresample \
    --disable-avdevice --disable-avfilter \
    --enable-decoder="$IMAGE_DECODERS,$VIDEO_DECODERS,$AUDIO_DECODERS" \
    --enable-demuxer="$IMAGE_DEMUXERS,$MEDIA_DEMUXERS" \
    --enable-parser="$PARSERS" --enable-bsf=h264_mp4toannexb,null --enable-protocol=file --extra-cflags=-O2 \
    > "$LOG-configure.log" 2>&1
make -j"$(nproc)" > "$LOG-build.log" 2>&1
make install >> "$LOG-build.log" 2>&1
ls -la "$OUT/lib"
