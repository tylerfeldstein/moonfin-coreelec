#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# A/V sync clips for BT-3.5-b: 1080p HEVC, a white frame and a 20 ms 1 kHz
# beep together every 2 s (2.002 s at 23.976: every 48th frame; the beep
# starts on the flash frame's pts), and a frame counter. One clip per audio route and frame rate:
#   avsync_<fps>_<audio>.mkv, fps 23976 / 24 / 60, audio eac3 / truehd / flac
# Run in moonfin-build: sh make_avsync_clips.sh [outdir]
# (default /out/media/avsync).
set -eu
OUT=${1:-/out/media/avsync}
mkdir -p "$OUT"
cd "$OUT"
FF="ffmpeg -hide_banner -loglevel error -y"
D=60
for fps in 23976 24 60; do
  case $fps in
    23976) R=24000/1001; N=48; P=2.002 ;;
    24) R=24; N=48; P=2 ;;
    60) R=60; N=120; P=2 ;;
  esac
  # Every N-th frame is white; its pts is k*P exactly, and the beep starts
  # at k*P.
  V="color=c=black:s=1920x1080:r=$R:d=$D,drawbox=x=0:y=0:w=iw:h=ih:color=white:t=fill:enable='eq(mod(n\,$N)\,0)',drawtext=text='%{n}':x=40:y=40:fontsize=48:fontcolor=gray"
  B="if(lt(mod(t\,$P)\,0.02)\,0.5*sin(2*PI*1000*t)\,0)"
  A="aevalsrc=exprs='$B|$B':c=stereo:s=48000:d=$D"
  $FF -f lavfi -i "$V" -c:v libx265 -preset ultrafast -x265-params log-level=error -pix_fmt yuv420p avsync_v_$fps.mkv
  $FF -i avsync_v_$fps.mkv -f lavfi -i "$A" -map 0:v -map 1:a -c:v copy -c:a eac3 -b:a 640k avsync_${fps}_eac3.mkv
  $FF -i avsync_v_$fps.mkv -f lavfi -i "$A" -map 0:v -map 1:a -c:v copy -c:a truehd -strict -2 avsync_${fps}_truehd.mkv
  $FF -i avsync_v_$fps.mkv -f lavfi -i "$A" -map 0:v -map 1:a -c:v copy -c:a flac avsync_${fps}_flac.mkv
  rm -f avsync_v_$fps.mkv
done
sha256sum avsync_*.mkv > SHA256SUMS
ls -l
