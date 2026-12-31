set -eo pipefail
alive() { sleep 1; A=$(timeout 10 python3 tune.py wlp1s0 | grep chanspec) || { echo "CHIP DEAD: reboot, do not reload"; exit 9; }; echo "  alive: $A"; sync; }
P=$(pgrep -f '^bash /opt/swrx/start.sh' || true); [ -n "$P" ] && kill -TERM $P; for i in $(seq 40); do pgrep -x swrx >/dev/null || break; sleep .2; done
cd "$(dirname "$0")/../../fw"; nmcli device set wlp1s0 managed no; bash fwload.sh phase8 | grep -o 'fpv-ph.'; nmcli device set wlp1s0 managed no; ip link set wlp1s0 up; sleep 3; alive
timeout 8 python3 /tmp/tn.py 5877; for n in 2; do timeout 15 python3 /tmp/e16.py $n || echo not clean; alive; done; timeout 8 python3 /tmp/tn.py 0
