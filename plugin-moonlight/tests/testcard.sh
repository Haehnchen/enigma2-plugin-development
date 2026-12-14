#!/bin/sh
set -eu
# Four seconds of H.264 with one Annex B access unit delimiter per frame.
ffmpeg -v error -f lavfi -i "color=c=0x0b172a:size=1280x720:rate=60" -t 4 \
  -vf "drawbox=x=96:y=106:w=60:h=6:c=0x47dfc7:t=fill,
       drawtext=font=DejaVuSans:text='MOONLIGHT   VIDEO TEST':fontsize=26:fontcolor=0x47dfc7:x=96:y=150,
       drawtext=font=DejaVuSans:text='H.264   720p':fontsize=86:fontcolor=white:x=91:y=235,
       drawtext=font=DejaVuSansMono:text='60 fps    frame %{n}':fontsize=32:fontcolor=0xb6cce3:x=96:y=380,
       drawbox=x=96:y=560:w=1088:h=8:c=0x273b54:t=fill,
       drawtext=font=DejaVuSans:text='●':fontsize=56:fontcolor=0x47dfc7:x=74+1088*n/239:y=543" \
  -an -force_key_frames 0.083333 -c:v libx264 -preset veryfast -tune zerolatency -x264-params aud=1:keyint=60:bframes=0 \
  -f h264 -y "$1"
