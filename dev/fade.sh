#!/usr/bin/env bash
# On the Switch, as root, with a VTX on air: fade.sh SECONDS MS[,1]...
# For each loss length: every 5 s the signal is replaced by noise for MS milliseconds; prints how long the picture took to come back.
# ",1" also moves the lock to a random place, as if the camera had been restarted. Example: fade.sh 24 100 1000 1000,1
D=$(dirname "$0"); T=$1; shift; L=load
for f in "$@"; do bash "$D/run.sh" $L SWRX_FADE=$f >/dev/null 2>&1; L=keep; for i in $(seq 100); do grep -q "packet buf\|radio:" /tmp/rx.log && break; sleep .2; done
	sleep "$T"; cp /tmp/rx.log "/tmp/fade-$f.log"; echo "loss $f ms: $(grep ^FADE /tmp/rx.log | sed 's/FADE back after //;s/FADE //' | paste -sd, )"; done
