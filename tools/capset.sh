#!/usr/bin/env bash
# sudo bash capset.sh NAME [COUNT]: COUNT captures per antenna with the gain held, into cap/NAME-c<core>-<n>.u32
cd "$(dirname "$0")" && mkdir -p cap || exit 1
P="python3 fpv_ioctl.py -I wlp1s0"; bad=0
$P info
for i in $(seq -w 1 ${2:-12}); do for c in 0 1; do
	$P capture cap/$1-c$c-$i.u32 --core $c --lock-gain --burst >/tmp/capset.out 2>&1 && grep -q 'hash ok' /tmp/capset.out || { bad=$((bad+1)); cat /tmp/capset.out; }
	sleep 0.0$((RANDOM % 90 + 10))
done; done
echo "$1: failures $bad"; $P info; chown -R "${SUDO_USER:-root}": cap
