#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Clips with the shape of seven real titles (stream lists as ffprobe reports them),
# for the end-to-end runs of test/e2e/run_shapes.py under MAML_FAKE_HW=1.
# Run inside the moonfin-build container:
#
#   sh /repo/player/test/e2e/make_shape_clips.sh /out/media/shapes /build/player/make_dv_clip
#
# Each clip is 16 s of 3840x2160 HEVC from x265, with the stream order,
# codecs, rates, Dolby Vision layout and HDR signalling of its title:
#
#   shape_p7.mkv      P7 FEL (real RPU, FEL by its NLQ) + HDR10+ SEI, 23.976,
#                    1 TrueHD 5.1 (default), 2 AC-3 5.1 "Compatibility Track",
#                    3 SRT eng, 4 SRT eng SDH, 5 PGS fre forced
#   shape_p7b.mkv    the same layout as p7 (a second FEL title)
#   shape_p81.mkv   P8.1 (dvvC, compat 1), 24.000, 1 E-AC-3 5.1,
#                    2 SRT eng forced default, 3 SRT eng
#   shape_p81plus.mkv    P8.1 + HDR10+ SEI, 24.000, 1 E-AC-3 5.1, 2 SRT, 3 SRT
#   shape_dtshd.mkv   P8.1 + HDR10+ SEI, 23.976, 1 DTS-HD MA 5.1 (core + EXSS
#                    with an XLL asset, src/audio/tests/make_dtshd.py),
#                    2 SRT, 3 SRT, 4 PGS
#   shape_hdr10.mkv  HDR10 (no DV), 23.976, 1 TrueHD 5.1 (default),
#                    2 E-AC-3 5.1, 3 PGS, and a JPEG cover attachment, which
#                    libavformat lists as an attached-picture video stream
#                    after the others (the remux has one)
#   shape_sdr.mkv    SDR HEVC Main (8-bit) BT.709, 23.976, 1 E-AC-3 5.1,
#                    2 SRT eng forced default, 3 SRT
#   shape_mel.mkv       the p7 layout with a Profile 7 MEL RPU
#
# Differences from the real titles that the container cannot remove:
#   - TrueHD is 5.1, not 7.1 Atmos (ffmpeg's TrueHD encoder takes no 7.1 and
#     no encoder makes Atmos or E-AC-3 JOC). The IEC 61937 route (MAT on
#     surround71 at 192 kHz, 8 channels) is the same for both.
#   - The EL NAL is a copy of base-layer bytes and does not decode; the
#     fake decoder does not decode anyway.
#   - The DTS-HD MA XLL payload is filler: libavcodec's decoder reports core
#     DTS, the dca parser reports DTS-HD MA (the player uses the parser,
#     src/demux/demuxer.cpp dts_profile_from_parser).
set -eu
OUT=${1:?output directory}
DVCLIP=${2:?make_dv_clip binary}
SYSROOT=${MOONFIN_SYSROOT:-/out/sysroot}
HERE=$(cd "$(dirname "$0")" && pwd)
DTSHD="$HERE/../../src/audio/tests/make_dtshd.py"
mkdir -p "$OUT"
WORK=$(mktemp -d /tmp/g1clips.XXXXXX)
trap 'rm -rf "$WORK"' EXIT
cd "$WORK"
FF="ffmpeg -hide_banner -loglevel error -y"
T=16
dvclip() {
  "$SYSROOT/usr/lib/ld-linux-aarch64.so.1" --library-path "$SYSROOT/usr/lib" "$DVCLIP" "$@"
}

cat > a.srt <<'SRT'
1
00:00:01,000 --> 00:00:03,000
First cue

2
00:00:05,000 --> 00:00:07,000
Second cue

3
00:00:09,000 --> 00:00:11,000
Third cue

4
00:00:13,000 --> 00:00:15,000
Fourth cue
SRT

# Base videos. HDR10 static metadata as UHD Blu-ray masters carry it.
PQF="setparams=color_primaries=bt2020:color_trc=smpte2084:colorspace=bt2020nc:range=tv"
SDRF="setparams=color_primaries=bt709:color_trc=bt709:colorspace=bt709:range=tv"
PQ="-color_primaries bt2020 -color_trc smpte2084 -colorspace bt2020nc -color_range tv"
X265PQ="keyint=24:min-keyint=24:bframes=3:crf=34:hdr10=1:repeat-headers=0:colorprim=bt2020:transfer=smpte2084:colormatrix=bt2020nc:master-display=G(13250,34500)B(7500,3000)R(34000,16000)WP(15635,16450)L(10000000,50):max-cll=1000,400:log-level=error"
X265SDR="keyint=24:min-keyint=24:bframes=3:crf=34:repeat-headers=0:colorprim=bt709:transfer=bt709:colormatrix=bt709:log-level=error"
$FF -f lavfi -i "testsrc2=size=3840x2160:rate=24000/1001,format=yuv420p10le,$PQF" -t $T \
    -c:v libx265 -preset ultrafast -profile:v main10 -x265-params "$X265PQ" $PQ v2398pq.mkv
$FF -f lavfi -i "testsrc2=size=3840x2160:rate=24,format=yuv420p10le,$PQF" -t $T \
    -c:v libx265 -preset ultrafast -profile:v main10 -x265-params "$X265PQ" $PQ v24pq.mkv
$FF -f lavfi -i "testsrc2=size=3840x2160:rate=24000/1001,format=yuv420p,$SDRF" -t $T \
    -c:v libx265 -preset ultrafast -profile:v main -x265-params "$X265SDR" \
    -color_primaries bt709 -color_trc bt709 -colorspace bt709 v2398sdr.mkv

# Audio, each 5.1 from a 440 Hz tone (left and right differ so a wrong map shows).
A51="aevalsrc=exprs=sin(2*PI*440*t)|sin(2*PI*550*t)|sin(2*PI*660*t)|0.1*sin(2*PI*55*t)|sin(2*PI*770*t)|sin(2*PI*880*t):c=5.1(side):s=48000:d=$T"
$FF -f lavfi -i "$A51" -c:a truehd -strict -2 truehd.mka
$FF -f lavfi -i "$A51" -c:a ac3 -b:a 640k ac3.mka
$FF -f lavfi -i "$A51" -c:a eac3 -b:a 768k eac3.mka
$FF -f lavfi -i "$A51" -c:a dca -strict -2 -b:a 1509k -f dts core.dts
python3 -I "$DTSHD" ma core.dts dtshd_ma.dts
$FF -f dts -i dtshd_ma.dts -c copy dtshd_ma.mka

# A cover image (some remuxes have one).
$FF -f lavfi -i "testsrc=size=600x900:rate=1" -frames:v 1 cover.jpg

SUBMETA_TRON="-metadata:s:s:0 language=eng -metadata:s:s:1 language=eng -metadata:s:s:1 title=SDH"

# p7, p7b and mel: video, TrueHD (default, "Dolby Atmos 7.1 Mix"), AC-3 compatibility, 2 SRT.
$FF -i v2398pq.mkv -i truehd.mka -i ac3.mka -i a.srt -i a.srt \
    -map 0:v -map 1:a -map 2:a -map 3:s -map 4:s -c copy -c:s srt \
    -metadata:s:a:0 language=eng -metadata:s:a:0 title="Dolby Atmos 7.1 Mix" \
    -metadata:s:a:1 language=eng -metadata:s:a:1 title="Compatibility Track" \
    $SUBMETA_TRON -disposition:a:0 default -disposition:a:1 0 -disposition:s:0 0 -disposition:s:1 0 p7base.mkv
dvclip --dv p7fel --hdr10plus p7base.mkv "$OUT/shape_p7.mkv"
dvclip --dv p7fel --hdr10plus p7base.mkv "$OUT/shape_p7b.mkv"
dvclip --dv p7mel --hdr10plus p7base.mkv "$OUT/shape_mel.mkv"

# p81 and p81plus: 24.000, E-AC-3 only, a forced default SRT then a plain SRT.
$FF -i v24pq.mkv -i eac3.mka -i a.srt -i a.srt -map 0:v -map 1:a -map 2:s -map 3:s -c copy -c:s srt \
    -metadata:s:a:0 language=eng -metadata:s:s:0 language=eng -metadata:s:s:0 title=Forced \
    -metadata:s:s:1 language=eng -disposition:a:0 default -disposition:s:0 default+forced -disposition:s:1 0 \
    p81_24.mkv
dvclip --dv p81 --no-pgs p81_24.mkv "$OUT/shape_p81.mkv"
dvclip --dv p81 --hdr10plus --no-pgs p81_24.mkv "$OUT/shape_p81plus.mkv"

# dtshd: 23.976, DTS-HD MA only, 2 SRT, then PGS from make_dv_clip.
$FF -i v2398pq.mkv -i dtshd_ma.mka -i a.srt -i a.srt -map 0:v -map 1:a -map 2:s -map 3:s -c copy -c:s srt \
    -metadata:s:a:0 language=eng -metadata:s:a:0 title="Original 5.1 Surround Mix" \
    -metadata:s:s:0 language=eng -metadata:s:s:0 title=Dialogue -metadata:s:s:1 language=eng \
    -metadata:s:s:1 title=SDH -disposition:a:0 default -disposition:s:0 0 -disposition:s:1 0 p81_dtshd.mkv
dvclip --dv p81 --hdr10plus p81_dtshd.mkv "$OUT/shape_dtshd.mkv"

# hdr10: HDR10, TrueHD (default) + E-AC-3, PGS, cover.
$FF -i v2398pq.mkv -i truehd.mka -i eac3.mka -map 0:v -map 1:a -map 2:a -c copy \
    -metadata:s:a:0 language=eng -metadata:s:a:1 language=eng -metadata:s:a:1 title="E-AC3 JOC" \
    -disposition:a:0 default -disposition:a:1 0 hdr10.mkv
dvclip --dv none --cover cover.jpg hdr10.mkv "$OUT/shape_hdr10.mkv"

# sdr: SDR 8-bit, E-AC-3, forced default SRT, SRT.
$FF -i v2398sdr.mkv -i eac3.mka -i a.srt -i a.srt -map 0:v -map 1:a -map 2:s -map 3:s -c copy -c:s srt \
    -metadata:s:a:0 language=eng -metadata:s:s:0 language=eng -metadata:s:s:0 title=Forced \
    -metadata:s:s:1 language=eng -metadata:s:s:1 title=SDH \
    -disposition:v:0 default -disposition:a:0 default -disposition:s:0 default+forced -disposition:s:1 0 \
    "$OUT/shape_sdr.mkv"

cd "$OUT"
sha256sum shape_*.mkv > SHA256SUMS
ls -l shape_*.mkv
