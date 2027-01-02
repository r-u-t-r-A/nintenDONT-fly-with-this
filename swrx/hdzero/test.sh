#!/usr/bin/env bash
# Made-up streams through the whole receiver. A row fails if too few frames come out or too many cells are wrong.
cd "$(dirname "$0")"; bad=0
row() { # least frames, most wrong cells, then the options
  local min=$1 max=$2 out; shift 2
  out=$(./hdzrx ${MODE:-check} --level 60 "$@")
  awk -v min="$min" -v max="$max" -v o="${MODE:-check} $*" '/^frames sent/{gsub(/[,;(]/," "); for(i=1;i<=NF;i++){if($i=="received")r=$(i+1); if($i=="sent"&&!s)s=$(i+1); if($i=="sent"&&$(i+1)~/^[0-9]+$/&&i>3)u=$(i+1); if($i=="wrong")w=$(i+1)}; ok=(r>=min&&w+0<=max+0&&u==0); printf "%-5s %3d of %3d frames, cells wrong %-9s %s\n",ok?"ok":"FAIL",r,s,w,o; exit !ok}' <<<"$out" || bad=1
}
for r in 23.6 24.8 25.5; do
  row 20 3e-4   --rate $r --frames 20 --snr 200
  row 20 2e-4   --rate $r --frames 20 --snr 22
  row 20 4e-3   --rate $r --frames 20 --snr 20 --off 520
  row 20 4e-3   --rate $r --frames 20 --snr 20 --off -520 --carrier 40000
  row 20 6e-3   --rate $r --frames 20 --snr 20 --droop 13 --echo 0.2 --off 520
  row 26 1.2e-2 --rate $r --frames 30 --snr 20 --off 520 --gap-every 77440 --gap-told 2 --gap-jitter 0.5
  row 26 4e-3   --rate $r --frames 30 --snr 20 --off 520 --gap-every 1200000 --gap-told 0
done
row 20 2e-4 --frames 20 --snr 22 --strips 10
row 20 2e-4 --frames 20 --snr 22 --one-thread
MODE=ring row 30 2e-4 --frames 30 --snr 22
MODE=ring row 28 1.5e-3 --frames 30 --snr 22 --off 520 --gap-every 1200000 --gap-told 1.5
[ $bad = 0 ] && echo "all as expected" || { echo "NOT all as expected"; exit 1; }
