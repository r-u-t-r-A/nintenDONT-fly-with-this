#!/usr/bin/env bash
# Builds swrx beside this script. Works on the Switch (aarch64) and, for the bench and a compile check, on a PC.
set -eu; cd "$(dirname "$0")"; D=dsp; O=${O:-build/obj}; mkdir -p $O
# HDZero: hdzero/hdz (from fpvDROID) and hdzero/rx. hdzero/build.sh makes a program of its own of them, for tests
H=hdzero; [ "$(uname -m)" = aarch64 ] && M="-mcpu=cortex-a57" || M="-march=native"
for f in video acquire burst_lock carrier_span channel_filter dc_restore deinterlace demod field_rhythm filter_colour fold line_draw line_hold line_separator picture_filters step_grid sync_levels vert_sync log spectrum; do [ $O/$f.o -nt $D/$f.cpp ] || echo $D/$f.cpp; done | xargs -r -P${J:-3} -I{} sh -c "g++ -std=c++20 -O3 -ffast-math $M -c {} -o $O/\$(basename {} .cpp).o"
for f in $H/hdz/*.cpp $H/rx/{chip,osd,rate,receiver,stream}.cpp; do o=$O/hdz_$(basename $f .cpp).o; [ -f $o ] && [ -z "$(find $f $H/hdz $H/rx -newer $o \( -name '*.h' -o -path $f \) 2>/dev/null)" ] || echo "$f $o"; done | xargs -r -L1 -P${J:-3} sh -c "exec g++ -std=c++20 -O3 -ffast-math $M -c \$0 -o \$1"
for f in chip stitch direct flow web view hd main; do [ -z "$(find src $([ $f = hd ] && echo $H/rx $H/hdz) -newer $O/$f.o \( -name '*.h' -o -name $f.cpp \) 2>/dev/null)" ] && [ -f $O/$f.o ] || echo src/$f.cpp; done | xargs -P${J:-3} -I{} sh -c "g++ -std=c++20 -O3 -fno-math-errno -fno-trapping-math -fassociative-math -fno-signed-zeros -freciprocal-math $M -Wall -Wno-misleading-indentation -I$D -Isrc -c {} -o $O/\$(basename {} .cpp).o"
g++ $O/*.o -pthread $([ "$(uname -m)" = aarch64 ] && echo -lX11 -lXext -ldl) -o swrx && echo built swrx
