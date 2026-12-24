#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Generates the player's test clips with ffmpeg in the moonfin-build
# container (Debian's ffmpeg 7.1: libx265, libx264, libsvtav1, truehd, dca,
# eac3, srt, ass). Small and short: 6 s, 1920x1080 for HEVC, 1280x720 for the
# rest. Run inside the container:
#
#   docker exec moonfin-build sh /repo/player/test/media/make_media.sh \
#       /out/media/video /build/player/make_dv_clip
#
# Arguments: output directory, the make_dv_clip binary (built by the player's
# CMake; optional, the DV Profile 7 clip is skipped without it). make_dv_clip
# links the box's libraries, so it runs through the sysroot's loader.
#
# Clips (every one has a known layout; test/test_media.cpp checks them):
#   hevc_main10_hdr10.mkv  HEVC Main 10 PQ/BT.2020 23.976, TrueHD 5.1 (eng,
#                          default), E-AC-3 5.1 (eng "Commentary"), DTS 5.1
#                          (ger), AAC 2.0 (fre); SRT (eng), ASS (eng "Signs",
#                          forced)
#   dv_p7_fel.mkv          the clip above with a dvcC Profile 7 record, NAL 63
#                          and NAL 62 per frame, and a PGS track (make_dv_clip)
#   hevc_main10.hevc       the HEVC video alone as Annex B elementary stream
#   avc_high_sdr.mkv       H.264 High 8-bit SDR 24 fps, AC-3 5.1
#   av1_10bit_hdr10.mkv    AV1 Main 10-bit PQ 23.976, AAC 2.0
#   hevc_eac3.mp4          HEVC Main 10 + E-AC-3 in MP4 (the static stream of
#                          an MP4 source)
set -eu
OUT=${1:?output directory}
DVCLIP=${2:-}
SYSROOT=${MOONFIN_SYSROOT:-/out/sysroot}
mkdir -p "$OUT"
cd "$OUT"
FF="ffmpeg -hide_banner -loglevel error -y"
T=6

# Subtitle sources.
cat > subs.srt <<'SRT'
1
00:00:00,500 --> 00:00:01,500
First cue

2
00:00:02,000 --> 00:00:03,000
<i>Second</i> cue
two lines

3
00:00:04,000 --> 00:00:05,500
Third cue
SRT
cat > subs.ass <<'ASS'
[Script Info]
ScriptType: v4.00+
PlayResX: 1920
PlayResY: 1080

[V4+ Styles]
Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding
Style: Default,Arial,48,&H00FFFFFF,&H000000FF,&H00000000,&H00000000,0,0,0,0,100,100,0,0,1,2,0,2,10,10,40,1

[Events]
Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text
Dialogue: 0,0:00:01.00,0:00:02.00,Default,,0,0,0,,Sign {\i1}one{\i0}
Dialogue: 0,0:00:03.00,0:00:04.50,Default,,0,0,0,,Sign two
ASS

# ffmpeg 7 takes the colour properties for the encoder and the container
# from the frames, so they are set on the frames (setparams), not only as
# encoder options.
PQF="setparams=color_primaries=bt2020:color_trc=smpte2084:colorspace=bt2020nc:range=tv"
SDRF="setparams=color_primaries=bt709:color_trc=bt709:colorspace=bt709:range=tv"
PQ="-color_primaries bt2020 -color_trc smpte2084 -colorspace bt2020nc -color_range tv"
X265P="keyint=24:min-keyint=24:bframes=3:hdr10=1:repeat-headers=0:colorprim=bt2020:transfer=smpte2084:colormatrix=bt2020nc:master-display=G(13250,34500)B(7500,3000)R(34000,16000)WP(15635,16450)L(10000000,50):max-cll=1000,400:log-level=error"

# HEVC Main 10 HDR10 with four audio tracks and two text subtitles.
$FF -f lavfi -i "testsrc2=size=1920x1080:rate=24000/1001,format=yuv420p10le,$PQF" \
    -f lavfi -i "sine=frequency=440:sample_rate=48000" \
    -i subs.srt -i subs.ass -t $T \
    -filter_complex "[1:a]pan=5.1|c0=c0|c1=c0|c2=c0|c3=c0|c4=c0|c5=c0,asplit=3[a51a][a51b][a51c];[1:a]pan=stereo|c0=c0|c1=c0[a20]" \
    -map 0:v -map "[a51a]" -map "[a51b]" -map "[a51c]" -map "[a20]" -map 2:s -map 3:s \
    -c:v libx265 -preset ultrafast -profile:v main10 -x265-params "$X265P" $PQ \
    -c:a:0 truehd -strict -2 -c:a:1 eac3 -b:a:1 640k -c:a:2 dca -strict -2 -c:a:3 aac -b:a:3 128k \
    -c:s:0 srt -c:s:1 ass \
    -metadata:s:a:0 language=eng -metadata:s:a:1 language=eng -metadata:s:a:1 title=Commentary \
    -metadata:s:a:2 language=ger -metadata:s:a:3 language=fre \
    -metadata:s:s:0 language=eng -metadata:s:s:1 language=eng -metadata:s:s:1 title=Signs \
    -disposition:a:0 default -disposition:a:1 comment -disposition:a:2 0 -disposition:a:3 0 \
    -disposition:s:0 0 -disposition:s:1 forced \
    hevc_main10_hdr10.mkv

# The same video as an Annex B elementary stream.
$FF -i hevc_main10_hdr10.mkv -map 0:v -c copy -bsf:v hevc_mp4toannexb -f hevc hevc_main10.hevc

# H.264 High SDR with AC-3 5.1.
$FF -f lavfi -i "testsrc2=size=1280x720:rate=24,$SDRF" -f lavfi -i "sine=frequency=330:sample_rate=48000" -t $T \
    -filter_complex "[1:a]pan=5.1|c0=c0|c1=c0|c2=c0|c3=c0|c4=c0|c5=c0[a]" -map 0:v -map "[a]" \
    -c:v libx264 -preset veryfast -profile:v high -pix_fmt yuv420p -g 24 \
    -color_primaries bt709 -color_trc bt709 -colorspace bt709 \
    -c:a ac3 -b:a 448k -metadata:s:a:0 language=eng avc_high_sdr.mkv

# AV1 10-bit HDR10 with AAC.
$FF -f lavfi -i "testsrc2=size=1280x720:rate=24000/1001,format=yuv420p10le,$PQF" \
    -f lavfi -i "sine=frequency=550:sample_rate=48000" -t $T \
    -c:v libsvtav1 -preset 12 -g 24 $PQ -c:a aac -b:a 128k av1_10bit_hdr10.mkv

# HEVC + E-AC-3 in MP4.
$FF -i hevc_main10_hdr10.mkv -map 0:v -map 0:a:1 -c copy -tag:v hvc1 -movflags +faststart hevc_eac3.mp4

# Dolby Vision Profile 7 (dual layer as one track) with PGS.
if [ -n "$DVCLIP" ]; then
  "$SYSROOT/usr/lib/ld-linux-aarch64.so.1" --library-path "$SYSROOT/usr/lib" "$DVCLIP" \
      hevc_main10_hdr10.mkv dv_p7_fel.mkv
fi

rm -f subs.srt subs.ass
sha256sum *.mkv *.mp4 *.hevc > SHA256SUMS
ls -l
