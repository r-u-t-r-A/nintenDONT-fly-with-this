#!/usr/bin/env bash
# Builds hdzrx, the HDZero half of swrx as a program of its own (recordings, made-up signals, tests), beside this script: plain g++ (C++20), nothing else. On the Switch and on a PC.
# ARCH="..." for other machine flags (PC default: none = SSE2, four floats at a time like the A57).
set -eu; cd "$(dirname "$0")"; O=${O:-build/obj}; mkdir -p "$O"
[ "$(uname -m)" = aarch64 ] && M=${ARCH--mcpu=cortex-a57} || M=${ARCH-}
for f in hdz/*.cpp rx/*.cpp; do
  o=$O/$(basename "$f" .cpp).o
  [ -n "$(find hdz rx build.sh -newer "$o" \( -name '*.h' -o -path "$f" -o -name build.sh \) 2>/dev/null || true)" ] || [ ! -f "$o" ] && echo "$f $o"
done | xargs -r -L1 -P"${J:-3}" sh -c "exec g++ -std=c++20 -O3 -ffast-math $M ${EXTRA-} -Wall -Wextra -c \$0 -o \$1"
g++ "$O"/*.o ${EXTRA-} -pthread -o "${OUT:-hdzrx}" && echo "built ${OUT:-hdzrx}"
