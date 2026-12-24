#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Test clips, made with the container's ffmpeg 7.1 (the box's
# libraries have no Matroska muxer and no TrueHD/DTS encoder). Run inside
# moonfin-build:
#
#   docker exec moonfin-build sh /repo/player/src/audio/tests/make_audio_media.sh /out/media/audio
#
# Every clip is 4 s at 48 kHz unless noted. Channel test tones: each channel
# carries its own frequency, so a test can tell where it landed:
#   FL 440, FR 550, FC 660, LFE 70, BL 880, BR 990, SL 1100, SR 1320 Hz
#
#   truehd_51.mkv     TrueHD 5.1(side)           (lossless)
#   truehd_71.mkv     TrueHD 7.1 when the encoder takes it, else absent
#   truehd_441.mkv    TrueHD 5.1 at 44.1 kHz     (IEC rate 176.4 kHz)
#   eac3_51.mkv       E-AC-3 5.1(side) 640 kb/s
#   ac3_51.mkv        AC-3 5.1(side) 448 kb/s
#   dts_51.mkv        DTS core 5.1(side)
#   dtshd_ma.mkv      DTS core 5.1 + EXSS (lossless asset): profile DTS-HD MA
#   dtshd_hra.mkv     DTS core 5.1 + EXSS (XBR asset): profile DTS-HD HRA
#   flac_71.mkv       FLAC 7.1                   (lossless, for the channel map)
#   flac_51side.mkv   FLAC 5.1(side)
#   flac_51back.mkv   FLAC 5.1 (back pair)
#   aac_51.mkv        AAC LC 5.1
#   opus_51.mkv       Opus 5.1 back pair (libopus, mapping family 1)
#   aac_mono.mkv      AAC mono 440 Hz
#   pcm_s24_stereo.mkv PCM S24LE stereo
#   pcm_s16_21.mkv    PCM S16LE 2.1 (FL FR LFE)
#   gap_ac3.mkv       AC-3 stereo with a 500 ms hole in the timestamps at 2 s
# and <clip>.spdif references from the container's ffmpeg -f spdif.
set -eu
OUT=${1:?output directory}
HERE=$(dirname "$0")
mkdir -p "$OUT"
cd "$OUT"
FF="ffmpeg -hide_banner -loglevel error -y"
D=4

tone() {  # tone <layout> <expr list> -> raw lavfi input spec
  echo "aevalsrc=exprs=$2:c=$1:s=48000:d=$D"
}
S="0.3*sin(2*PI*"
FL="${S}440*t)"; FR="${S}550*t)"; FC="${S}660*t)"; LFE="${S}70*t)"
BL="${S}880*t)"; BR="${S}990*t)"; SL="${S}1100*t)"; SR="${S}1320*t)"

T71=$(tone 7.1 "$FL|$FR|$FC|$LFE|$BL|$BR|$SL|$SR")
T51S=$(tone "5.1(side)" "$FL|$FR|$FC|$LFE|$SL|$SR")
T51B=$(tone 5.1 "$FL|$FR|$FC|$LFE|$BL|$BR")

$FF -f lavfi -i "$T51S" -c:a truehd -strict -2 truehd_51.mkv
$FF -f lavfi -i "$T71" -c:a truehd -strict -2 truehd_71.mkv 2>/dev/null || rm -f truehd_71.mkv
$FF -f lavfi -i "aevalsrc=exprs=$FL|$FR|$FC|$LFE|$SL|$SR:c=5.1(side):s=44100:d=$D" -c:a truehd -strict -2 truehd_441.mkv
$FF -f lavfi -i "$T51S" -c:a eac3 -b:a 640k eac3_51.mkv
$FF -f lavfi -i "$T51S" -c:a ac3 -b:a 448k ac3_51.mkv
$FF -f lavfi -i "$T51S" -c:a dca -strict -2 dts_51.mkv
$FF -f lavfi -i "$T51S" -c:a dca -strict -2 -f dts core.dts
python3 -I "$HERE/make_dtshd.py" ma core.dts dtshd_ma.dts
python3 -I "$HERE/make_dtshd.py" hra core.dts dtshd_hra.dts
$FF -f dts -i dtshd_ma.dts -c copy dtshd_ma.mkv
$FF -f dts -i dtshd_hra.dts -c copy dtshd_hra.mkv
rm -f core.dts dtshd_ma.dts dtshd_hra.dts
$FF -f lavfi -i "$T71" -c:a flac flac_71.mkv
$FF -f lavfi -i "$T51S" -c:a flac flac_51side.mkv
$FF -f lavfi -i "$T51B" -c:a flac flac_51back.mkv
$FF -f lavfi -i "$T51B" -c:a aac -b:a 384k aac_51.mkv
$FF -f lavfi -i "$T51B" -c:a libopus -b:a 384k -mapping_family 1 opus_51.mkv
$FF -f lavfi -i "aevalsrc=exprs=$FL:c=mono:s=48000:d=$D" -c:a aac aac_mono.mkv
$FF -f lavfi -i "$(tone stereo "$FL|$FR")" -c:a pcm_s24le pcm_s24_stereo.mkv
$FF -f lavfi -i "$(tone 2.1 "$FL|$FR|$LFE")" -c:a pcm_s16le pcm_s16_21.mkv
# A timestamp hole: from 2 s on every packet is 500 ms later (Matroska
# time base 1 ms).
$FF -f lavfi -i "$(tone stereo "$FL|$FR")" -c:a ac3 gap_src.mkv
$FF -i gap_src.mkv -c copy -bsf:a "setts=ts=if(gte(PTS\,2000)\,PTS+500\,PTS)" gap_ac3.mkv
rm -f gap_src.mkv

# IEC 61937 references from the container's libavformat (61), for
# comparison with the box's (63), which the tests use as the reference.
for f in truehd_51 truehd_441 eac3_51 ac3_51 dts_51; do
  $FF -i $f.mkv -map 0:a:0 -c copy -f spdif $f.ffmpeg71.spdif
done
[ -f truehd_71.mkv ] && $FF -i truehd_71.mkv -map 0:a:0 -c copy -f spdif truehd_71.ffmpeg71.spdif
$FF -i dtshd_ma.mkv -map 0:a:0 -c copy -dtshd_rate 768000 -dtshd_fallback_time -1 -f spdif dtshd_ma.ffmpeg71.spdif
$FF -i dtshd_hra.mkv -map 0:a:0 -c copy -dtshd_rate 192000 -dtshd_fallback_time -1 -f spdif dtshd_hra.ffmpeg71.spdif
sha256sum *.mkv *.spdif > SHA256SUMS
ls -l
