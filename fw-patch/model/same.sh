#!/bin/bash
# same.sh OLD.bin NEW.bin: op 11 and 15 must do the same as before: every access to the chip's registers in the same order with the same
# values, the same 256 bytes of reply, the same 4 MB in the host. Instructions take no time here, else the clock would differ by some ns.
cd "$(dirname "$0")"; bad=0; n=0
while read -r a; do
  [ -z "$a" ] && continue; n=$((n+1))
  x=$(./sim "$1" blk=0 expect=0 $a | grep -E '^(ret|hash)'); y=$(./sim "$2" blk=0 expect=0 $a | grep -E '^(ret|hash)')
  if [ "$x" = "$y" ] && [ -n "$x" ]; then echo "same  $a | $(echo "$x" | grep -o 'stage.*why [0-9]*')"; else echo "DIFFERENT  $a"; echo "$x"; echo "$y"; bad=1; fi
done <<L
op=15 total=12288 fs=20.1
op=15 total=10752 fs=20.62 order=1 when=900
op=15 total=10752 fs=20.1 line=1
op=15 total=10752 fs=20.62 line=1 order=2 when=700
op=15 total=12288 fs=20.1 order=2
op=15 total=12288 fs=23.5
op=15 total=12288 fs=20.1 make=1.6
op=15 total=8192 fs=20.1 make=1.6 line=1 order=2
op=15 total=12288 fs=20.1 send=1.6
op=15 total=12288 badrate=1
op=15 total=12288 badrate=1 order=2 line=1
op=15 total=12288 fs=24.5
op=15 total=512 fs=20.1 tsf=4294967000
op=15 total=128 fs=20.1
op=15 total=12416 fs=20.1
op=15 total=12300 fs=20.1
op=15 total=12288 fs=20.1 more=0
op=15 total=12288 fs=20.1 more=7
op=15 total=12288 fs=20.1 more=1
op=15 total=4096 fs=20.1 host_off=1048576
op=15 total=12288 fs=20.1 norec=1
op=15 total=12288 fs=20.1 dead=1
op=15 total=12288 fs=20.1 slow_at=5000 slow_for=2000
op=11 total=128 fs=20.1 more=0
op=11 total=256 fs=20.1 more=0
op=11 total=512 fs=20.1 more=0
op=11 total=128 map=1
op=11 total=256 fs=20.1 more=3
op=11 total=256 fs=20.1 more=2 order=1
op=16 total=512
L
echo "$n cases"; exit $bad
