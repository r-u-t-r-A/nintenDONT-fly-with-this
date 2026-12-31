#!/usr/bin/env bash
# On the Switch, as root: runs the receiver from this folder instead of the installed one, log in /tmp/rx.log
# sudo bash dev/run.sh load [VAR=x ...]    fresh firmware (always the safe choice)
# sudo bash dev/run.sh keep [VAR=x ...]    the firmware that is loaded, ~10 s quicker
# sudo bash dev/run.sh stop                stop it and give wifi back
NMC=/run/NetworkManager/conf.d/90-fpv.conf; IF=${IF:-wlp1s0}; cd "$(dirname "$0")/.." || exit 1
case "${1:-}" in load|keep|stop) M=$1; shift ;; *) sed -n 2,5p "$0"; exit 2 ;; esac
[ "$(id -u)" = 0 ] && [ -n "${SUDO_USER:-}" ] || { echo "run with sudo"; exit 2; }
P=$(pgrep -f '^bash (/opt/swrx/)?start.sh' || true); [ -n "$P" ] && kill -TERM $P; for i in $(seq 40); do pgrep -x swrx >/dev/null || break; sleep .2; done
[ $M = stop ] && { rm -f $NMC; nmcli general reload conf; nmcli device set $IF managed yes; exit 0; }
# NetworkManager has to be off the chip before the firmware loads, or the order of its packet buffers is scrambled
mkdir -p "${NMC%/*}"; printf '[keyfile]\nunmanaged-devices+=interface-name:wlan0;interface-name:%s\n' $IF >$NMC; nmcli general reload conf; nmcli device set $IF managed no
[ $M = load ] && { bash fw/fwload.sh phase8 | grep -o 'fpv-ph.' || { echo "the firmware did not load: restart the Switch"; exit 1; }; nmcli device set $IF managed no; }
ip link set $IF up; cd swrx; export SWRX_RATE=1 KEEP_FW=1 "$@"; setsid bash start.sh >/tmp/rx.log 2>&1 </dev/null &
