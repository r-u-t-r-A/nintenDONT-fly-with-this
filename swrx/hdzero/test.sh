#!/usr/bin/env bash
# Made-up streams through the whole receiver. A row fails if too few frames come out or too many cells are wrong. J rows at a time (4), 0.2 GB each.
cd "$(dirname "$0")"; T=$(mktemp -d); trap 'rm -rf "$T"' EXIT; n=0
one() { # least frames, most wrong cells, then the options
  local min=$1 max=$2 out; shift 2
  out=$(./hdzrx ${MODE:-check} --level 60 "$@")
  awk -v min="$min" -v max="$max" -v o="${MODE:-check} $*" '/^frames sent/{gsub(/[,;(]/," "); for(i=1;i<=NF;i++){if($i=="received")r=$(i+1); if($i=="sent"&&!s)s=$(i+1); if($i=="sent"&&$(i+1)~/^[0-9]+$/&&i>3)u=$(i+1); if($i=="wrong")w=$(i+1)}; ok=(r>=min&&w+0<=max+0&&u==0); printf "%-5s %3d of %3d frames, cells wrong %-9s %s\n",ok?"ok":"FAIL",r,s,w,o; exit !ok}' <<<"$out"
}
row() { while [ "$(jobs -rp | wc -l)" -ge "${J:-4}" ]; do wait -n; done; n=$((n+1)); one "$@" >"$T/$(printf %03d $n)" & }
for r in 23.6 24.8 25.5; do
  row 20 3e-4   --rate $r --frames 20 --snr 200
  row 20 2e-4   --rate $r --frames 20 --snr 22
  row 20 4e-3   --rate $r --frames 20 --snr 20 --off 520
  row 20 4e-3   --rate $r --frames 20 --snr 20 --off -520 --carrier 40000
  row 20 6e-3   --rate $r --frames 20 --snr 20 --droop 13 --echo 0.2 --off 520
  row 26 1.2e-2 --rate $r --frames 30 --snr 20 --off 520 --gap-every 77440 --gap-told 2 --gap-jitter 0.5
  row 26 4e-3   --rate $r --frames 30 --snr 20 --off 520 --gap-every 1200000 --gap-told 0
done
row 28 8e-3   --frames 30 --snr 20 --off 520 --gap-every 77440 --pair 384 --gap-told 2 --gap-jitter 0.5   # as the Switch's recorder restarts
row 28 4e-3   --frames 30 --snr 22 --gap-stall 1200000 --stall-us 150                                     # and rests
row 20 2e-4 --frames 20 --snr 22 --strips 10
row 20 2e-4 --frames 20 --snr 22 --one-thread
wait; export MODE=ring; J=1      # in real time: one by one
row 30 2e-4 --frames 30 --snr 22
row 28 1.5e-3 --frames 30 --snr 22 --off 520 --gap-every 1200000 --gap-told 1.5
export MODE=fake                 # the chip's side too: its rate is off by something else on every channel (+520 ppm on R1, -520 on R3)
for off in 520 -530; do row 76 8e-3 --frames 90 --snr 22 --off $off --runs 132-735,104-106; done
wait; cat "$T"/*
! grep -q ^FAIL "$T"/* && [ "$(cat "$T"/* | wc -l)" = $n ] && echo "all as expected" || { echo "NOT all as expected"; exit 1; }
