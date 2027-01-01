#!/usr/bin/env bash
# sudo bash start.sh [-- extra swrx arguments]      (station.sh: the same without the page, for a page of somebody else)
# The receiver and its full-screen page on the Switch's own display. Quit in the page (or Ctrl+C) puts wifi and sleep back.
# The patched wifi firmware is loaded if it is not running; it is gone after a reboot. /lib/firmware is never changed.
set -u; export LC_ALL=C PATH="$PATH:/usr/sbin:/sbin"
HERE=$(cd "$(dirname "$0")" && pwd); IF=${IF:-wlp1s0}; PORT=${PORT:-47800}; U=${SUDO_USER:-}; [ "${1:-}" = -- ] && shift
[ "$(id -u)" = 0 ] && [ -n "$U" ] && [ "$U" != root ] || { sed -n 2p "$0"; exit 2; }
UIDN=$(id -u "$U"); H=$(getent passwd "$U" | cut -d: -f6)
asuser() { runuser -u "$U" -- env DISPLAY=:0 XAUTHORITY="$H/.Xauthority" XDG_RUNTIME_DIR=/run/user/$UIDN DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/$UIDN/bus HOME="$H" "$@"; }
exec 8>/run/swrx.lock; flock -n 8 || { echo "already running"; exit 0; }
say() { echo "$1"; asuser timeout 5 notify-send -t 8000 "FPV receiver" "$1" 2>/dev/null 8>&-; }
# Phase 8 sends straight into memory (three times the picture data) and needs the swdma module.
PH=7; KO="$HERE/fw/swdma.ko"; FWD="$HERE/fw"; [ -f "$KO" ] || { KO="$HERE/../kmod/swdma.ko"; FWD="$HERE/../fw"; }
[ -f "$KO" ] && [ -f "$FWD/phase8.bin" ] && { [ -e /dev/swdma ] || insmod "$KO" 2>/dev/null; } && PH=8
NMC=/run/NetworkManager/conf.d/90-swrx.conf; RX=""; UI=""; GOV=/sys/devices/system/cpu/cpufreq/policy0/scaling_governor; GOV0=""; TOP=/sys/devices/system/cpu/cpufreq/policy0/scaling_max_freq; TOP0=""
# only the page's own Chromium: the one with this profile folder
closepage() { pkill -TERM -u "$U" -f -- "--user-data-dir=$H/.cache/swrx-page" 2>/dev/null; for i in $(seq 25); do pgrep -u "$U" -f -- "--user-data-dir=$H/.cache/swrx-page" >/dev/null || return; sleep .2; done; pkill -KILL -u "$U" -f -- "--user-data-dir=$H/.cache/swrx-page"; }
closepage
finish() {
	trap - EXIT INT TERM
	[ -n "$GOV0" ] && echo "$GOV0" >"$GOV"
	[ -n "$TOP0" ] && echo "$TOP0" >"$TOP"
	closepage; [ -n "$RX" ] && kill "$RX" 2>/dev/null; wait 2>/dev/null
	rm -f "$NMC"; nmcli general reload conf 2>/dev/null
	asuser xset s on +dpms 2>/dev/null; nmcli device set "$IF" managed yes 2>/dev/null
}
trap finish EXIT; trap 'exit 130' INT TERM
# NetworkManager must not touch the chip from the moment it appears: its scan while the firmware starts mixes up the packet buffers
# (34-80 jumps instead of 2, fewer and shorter recordings). A file in /run: gone after a reboot, finish() removes it.
mkdir -p "${NMC%/*}"; printf '[keyfile]\nunmanaged-devices+=interface-name:wlan0;interface-name:%s\n' "$IF" >"$NMC"; nmcli general reload conf 2>/dev/null
nmcli device set "$IF" managed no 2>/dev/null
# Phase 8 anew each time: wifi traffic since the last start has mixed up the chip's packet buffers, which costs most of the picture.
if [ $PH = 8 ] && [ -z "${KEEP_FW:-}" ] || ! dmesg | grep 'brcmf.*Firmware version' | tail -1 | grep -q fpv-ph$PH; then
	FW="$FWD/fwload.sh"
	say "Loading the FPV firmware, about 10 seconds"; bash "$FW" phase$PH 8>&- || { say "The firmware did not load"; exit 1; }
	nmcli device set "$IF" managed no 2>/dev/null
fi
# full CPU clock while receiving: thousands of short requests a second are quicker that way. finish() puts it back.
# Up to 1.785 GHz: the "Console" setting of /etc/nvpmodel.conf, no overclocking (handheld is 1.428). finish() puts it back too.
[ -w "$TOP" ] && [ "$(cat "$TOP")" -lt 1785000 ] && TOP0=$(cat "$TOP") && echo 1785000 >"$TOP"
[ -w "$GOV" ] && GOV0=$(cat "$GOV") && echo performance >"$GOV"
ip link set "$IF" up || { say "No wifi interface $IF"; exit 1; }
systemd-inhibit --what=sleep:idle:handle-lid-switch --who=swrx --why="FPV picture on screen" env DISPLAY=:0 XAUTHORITY="$H/.Xauthority" "$HERE/swrx" "$IF" --ui "$HERE/ui" --port "$PORT" "$@" 8>&- & RX=$!
for i in $(seq 50); do (exec 3<>/dev/tcp/127.0.0.1/$PORT) 2>/dev/null && break; kill -0 $RX 2>/dev/null || { say "The receiver stopped"; exit 1; }; sleep .1; done
asuser xset s off -dpms 2>/dev/null
if [ -n "${NOPAGE:-}" ]; then wait $RX; exit 0; fi
asuser chromium-browser --app="http://127.0.0.1:$PORT/?own" --kiosk --start-fullscreen --user-data-dir="$H/.cache/swrx-page" --disable-gpu --no-first-run --no-default-browser-check --password-store=basic --disable-pinch --overscroll-history-navigation=0 --autoplay-policy=no-user-gesture-required ${PAGE_ARGS:-} >/run/swrx-page.log 2>&1 8>&- & UI=$!
wait -n $RX $UI; exit 0
