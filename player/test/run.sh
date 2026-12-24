#!/usr/bin/env bash
# The player's tests, in the build container, with the libraries of the box. The clips they play are made here the
# first time, with ffmpeg; there is no film in this repository.
set -euo pipefail
if [ "${1:-}" != "--in-container" ]; then
  exec docker exec moonfin-build bash /repo/player/test/run.sh --in-container
fi
[ -d /build/player ] || { echo "run ./moonfin build first" >&2; exit 1; }
cmake --build /build/player >/dev/null
[ -f /out/media/video/hevc_eac3.mp4 ] || sh /repo/player/test/media/make_media.sh /out/media/video /build/player/make_dv_clip
[ -f /out/media/shapes/shape_mel.mkv ] || sh /repo/player/test/e2e/make_shape_clips.sh /out/media/shapes /build/player/make_dv_clip
[ -f /out/media/live/live_other_size.ts ] || sh /repo/player/test/e2e/make_live_clips.sh /out/media/live
ctest --test-dir /build/player --output-on-failure -j"$(nproc)"
