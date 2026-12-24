#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Live television whose server goes over to another source inside the same
# connection, for test/e2e/run_live.py: two or three MPEG-TS files joined byte
# by byte. Every source is 5 s long with its own clock.
#
#   sh make_live_clips.sh OUTPUT_DIRECTORY
set -eu
OUT=${1:?output directory}
mkdir -p "$OUT"
cd "$OUT"
src() { # name, start time, size, rate, then the encoder and muxer options
  name=$1 at=$2 size=$3 rate=$4
  shift 4
  ffmpeg -hide_banner -loglevel error -y -f lavfi -i "testsrc2=size=$size:rate=$rate" \
    -f lavfi -i "sine=frequency=440:sample_rate=48000" -t 5 -map 0:v "$@" -pix_fmt yuv420p \
    -output_ts_offset "$at" -f mpegts "$name.ts"
}
R=60000/1001
H264="-c:v libx264 -preset ultrafast -g 60"
src silent 34 1280x720 $R $H264
src first 34 1280x720 $R $H264 -map 1:a -c:a aac -ac 2
src later 15440 1280x720 $R $H264 -map 1:a -c:a aac -ac 2
src pids 15440 1280x720 $R $H264 -map 1:a -c:a ac3 -ac 2 -mpegts_start_pid 0x200 -mpegts_service_id 7
src hevc 15440 1280x720 $R -c:v libx265 -preset ultrafast -x265-params log-level=error:keyint=60 -map 1:a -c:a ac3 -ac 2
src size 900 1920x1080 25 -c:v libx264 -preset ultrafast -g 25 -map 1:a -c:a mp2 -ac 2
cat silent.ts later.ts > live_sound_appears.ts
cat first.ts silent.ts > live_sound_ends.ts
cat later.ts first.ts > live_time_goes_back.ts
cat first.ts pids.ts first.ts > live_other_streams_and_back.ts
cat first.ts hevc.ts > live_other_codec.ts
cat first.ts size.ts > live_other_size.ts
