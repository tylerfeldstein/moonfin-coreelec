#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Subtitle fixtures, made in the moonfin-build container with its
# ffmpeg (Debian 7.1) and make_pgs_sup (the PGS source; FFmpeg has no PGS
# encoder). Every track follows one schedule, so the tests and the amlplay
# evidence know what to expect:
#   text   500-1500 ms, 2000-3000 ms, 4000-5500 ms
#   bitmap 1000 ms show (2 objects, one forced), 2000 clear,
#          3000 show (1 object), 4500 clear
#
#   make_sub_fixtures.sh <out dir> <make_pgs_sup binary>
#
# Writes: subs.srt subs.vtt subs.ass pgs.sup (sidecars), subs_all.mkv
# (0 H.264, 1 AAC, 2 SRT, 3 ASS, 4 WebVTT, 5 PGS, 6 DVD), subs_dvb.ts
# (H.264, AAC, DVB), subs_movtext.mp4 (H.264, AAC, mov_text).
set -eu
OUT=$1
PGSW=$2
SYSROOT=${MOONFIN_SYSROOT:-/out/sysroot}
mkdir -p "$OUT"
cd "$OUT"
FF="ffmpeg -hide_banner -loglevel error -y"

printf '1\r\n00:00:00,500 --> 00:00:01,500\r\nFirst <i>cue</i>\r\n\r\n2\r\n00:00:02,000 --> 00:00:03,000\r\n{\\an8}<b>Second</b> cue\r\nline two\r\n\r\n3\r\n00:00:04,000 --> 00:00:05,500\r\nThird & last\r\n' > subs.srt

cat > subs.vtt <<'VTT'
WEBVTT

00:00:00.500 --> 00:00:01.500
<v Narrator>First <i>cue</i></v>

00:00:02.000 --> 00:00:03.000 line:10%
<c.yellow>Second</c> cue &amp; more

00:00:04.000 --> 00:00:05.500
Third &lt;3
VTT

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
Dialogue: 0,0:00:00.50,0:00:01.50,Default,,0,0,0,,First {\i1}cue{\i0}
Dialogue: 0,0:00:02.00,0:00:03.00,Default,,0,0,0,,{\an8}Second\Nline two
Dialogue: 1,0:00:04.00,0:00:05.50,Default,Sign,0,0,0,,Third, with a comma
ASS

"$SYSROOT/usr/lib/ld-linux-aarch64.so.1" --library-path "$SYSROOT/usr/lib" "$PGSW" pgs.sup

V="-f lavfi -i testsrc2=size=640x360:rate=24 -f lavfi -i sine=frequency=440:sample_rate=48000"
VC="-c:v libx264 -preset veryfast -pix_fmt yuv420p -g 24 -c:a aac -b:a 96k -t 6"

# The .sup starts at 1 s; ffmpeg moves every input to start at 0 unless
# told otherwise (-itsoffset puts it back). PGS has no end times, so the
# transcodes to DVD and DVB take each picture's end from the next display
# set (-fix_sub_duration).
SUP="-itsoffset 1 -fix_sub_duration -i pgs.sup"

$FF $V -i subs.srt -i subs.ass -i subs.vtt $SUP $SUP \
    -map 0:v -map 1:a -map 2:s -map 3:s -map 4:s -map 5:s -map 6:s $VC \
    -c:s:0 srt -c:s:1 ass -c:s:2 copy -c:s:3 copy -c:s:4 dvdsub \
    -metadata:s:s:0 language=eng -metadata:s:s:1 language=eng -metadata:s:s:1 title=Signs \
    -metadata:s:s:2 language=ger -metadata:s:s:3 language=fre -metadata:s:s:4 language=spa \
    -disposition:s:3 forced subs_all.mkv

$FF $V $SUP -map 0:v -map 1:a -map 2:s $VC -c:s dvbsub -metadata:s:s:0 language=ita subs_dvb.ts

$FF $V -i subs.srt -map 0:v -map 1:a -map 2:s $VC -c:s mov_text -metadata:s:s:0 language=eng subs_movtext.mp4

sha256sum subs.srt subs.vtt subs.ass pgs.sup subs_all.mkv subs_dvb.ts subs_movtext.mp4 > SHA256SUMS
