#!/usr/bin/env bash
# The video test's videos (tests/mediatest.c, v01.24), from an H.264 + AAC MP4 (a PS4 clip, say), with a
# PC FFmpeg that has the wmv2 and wmav2 encoders (scripts/build-ffmpeg-media.sh notes one at
# ~/wineps4-build/ffmpeg-host). Run in WSL. app/package.sh puts them in /app0/tests/media.
#   scripts/make-test-media.sh [source.mp4]     (default: the newest clips/*.mp4)
#   test.mp4   the source's first 8 s, streams copied (H.264 + AAC): Media Foundation's MP4 path
#   test.wmv   the same as WMV2 640x360 + WMA2 (ASF): DirectShow's and Media Foundation's Windows Media path
#   test.h264  test.mp4's pictures as a raw H.264 stream (Annex B): the H.264 decoder MFT fed directly
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
FF="${FFMPEG:-$HOME/wineps4-build/ffmpeg-host/bin/ffmpeg}"
OUT="${WINEPS4_MEDIA_TEST:-$HOME/wineps4-build/media-test}"
SRC="${1:-$(ls -t "$HERE"/../clips/*.mp4 2>/dev/null | head -1)}"
[ -n "$SRC" ] && [ -f "$SRC" ] || { echo "no source MP4 (give one)" >&2; exit 1; }
[ -x "$FF" ] || { echo "no PC FFmpeg at $FF (FFMPEG=...)" >&2; exit 1; }
mkdir -p "$OUT"
"$FF" -hide_banner -loglevel error -y -i "$SRC" -t 8 -c copy -movflags +faststart "$OUT/test.mp4"
"$FF" -hide_banner -loglevel error -y -i "$OUT/test.mp4" -vf scale=640:360 -c:v wmv2 -b:v 1500k -c:a wmav2 -b:a 128k \
    -ar 44100 "$OUT/test.wmv"
"$FF" -hide_banner -loglevel error -y -i "$OUT/test.mp4" -c:v copy -bsf:v h264_mp4toannexb -an "$OUT/test.h264"
ls -la "$OUT"/test.*
