#!/bin/bash
# stream.sh NEW.bin: op 17 in the model, all cases in parallel. Each must come out as its line says.
cd "$(dirname "$0")"; export I="$1"
one() { r=$(timeout 58 ./sim "$I" op=17 $1 2>&1) && echo "PASS  $1 | $(echo "$r" | grep -oE '(made.*why [0-9]|[0-9]* samples right|[0-9]* frames lost|^.*ms, [0-9.]* M)' | tr '\n' ' ' | cut -c1-260)" || { echo "FAIL  $1"; echo "$r"; }; }
export -f one
grep -v '^#' <<'L' | tr '\n' '\0' | xargs -0 -P 8 -I{} bash -c 'one "$1"' _ {} | tee /tmp/stream.$$; n=$(grep -c ^PASS /tmp/stream.$$); f=$(grep -c ^FAIL /tmp/stream.$$); rm /tmp/stream.$$; echo "$n passed, $f failed"; [ $f = 0 ]
total=1376256 limit_ms=1800 stalls=0
total=1376256 limit_ms=1800 stalls=0 order=2 tsf=4293967296 fs=24.2
total=1376256 limit_ms=1800 stalls=1 over=0 fs=25.5
total=4194304 limit_ms=1800 why=2 stalls=0
total=1441792 limit_ms=1800 stalls=0 order=1 fs=25.5
total=262144 stalls=3 slow_at=100000 slow_for=3000
total=262144 stalls=0 halt_at=150000 why=1
total=262144 halt_at=101000 why=1 stalls=1 slow_at=100000 slow_for=3000 slow_send=5
total=262144 halt_at=900 why=1 host_us=100 stalls=0
total=262144 limit_ms=50 why=2 stalls=0
total=262144 limit_ms=1 why=2 stalls=0
total=262144 badrate=1 why=0
total=262144 badrate=1 thr=100 stalls=5 order=1
total=262144 late_at=60000 late_for=60000 lost=1
total=262144 late_at=60000 late_for=15000
total=262144 batch=8 win=320 stalls=0
total=262144 batch=4 win=320 stalls=0
total=524288 fs=29 stalls=100 thr=34
total=524288 fs=27 stalls=100 thr=34 order=2 over=0
total=262144 dead_at=70000 clean=0 why=2 limit_ms=300
total=262144 norec=1 clean=1 why=2 limit_ms=100
total=262144 when=900 fs=22.4 stalls=0
total=262144 over=0 batch=1 fs=20
total=262144 batch=31 win=450 stalls=0
total=262144 tsf=4294867296 halt_at=200000 why=1
total=65536 fs=20.1 line=1 thr=24 win=320 stalls=0
total=32768 stalls=0
total=32896 stalls=0
total=256 stalls=0
total=128 stalls=0
total=4194432 status=2
total=262144 limit_ms=0 status=2
total=262144 limit_ms=1801 status=2
total=262144 batch=0 over=0 status=2
total=262144 batch=0 over=1 status=2
total=262144 batch=32 over=0 status=2
total=262145 status=2
total=262144 more=0 status=2
total=262144 more=7 status=2
total=262144 more=6 status=2
total=49792 v0=69146 order=2 fs=25.66 batch=16 over=0 win=450 limit_ms=1000 host_us=20 thr=33 rd=150 wr=50 make=1.1
total=39680 v0=40431 order=2 fs=24.01 batch=2 over=1 win=350 limit_ms=1000 host_us=100 thr=33 rd=150 wr=50 make=1.16
total=262144 win=319 status=2
total=262144 win=501 status=2
total=262144 nr=1 status=2
total=262144 nr=2 status=2
total=262144 timeout=-1 status=2
total=262144 gain=8 pass=1
total=262144 miss=128 pass=1
total=10240 v0=1471 stalls=0
total=10240 v0=1470 stalls=0
total=10240 v0=1466 stalls=0
total=10240 v0=1456 stalls=0
L
