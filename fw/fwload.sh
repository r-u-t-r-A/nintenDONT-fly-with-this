#!/usr/bin/env bash
# sudo bash fwload.sh stock | phase7 | phase8        (make-images.sh builds the phase images)
# Loads one image through the kernel's firmware search path. /lib/firmware is never changed; a reboot undoes it.
set -u; export LC_ALL=C PATH="$PATH:/usr/sbin:/sbin"
HERE=$(cd "$(dirname "$0")" && pwd); NAME=brcmfmac4356A3-pcie.bin; P=/sys/module/firmware_class/parameters/path
# Unloading the driver while the chip is dead panics Linux. A timeout since the last firmware start means: reboot instead.
chip_dead() { awk '/brcmf.*Firmware version/{d=0} /brcmf.*Timeout on response/{d=1} END{exit !d}'; }
if dmesg | chip_dead; then echo "wifi chip stopped answering: NOT reloading the driver, please reboot the Switch" >&2; exit 3; fi
case "${1:-}" in
stock) rm -f /opt/fpvfw/brcm/$NAME; printf %s /lib/firmware/ >$P ;;
phase[2-9]*) (cd "$HERE" && grep " $1.bin\$" SHA256SUMS | sha256sum -c --quiet) || exit 1
	mkdir -p /opt/fpvfw/brcm && cp "$HERE/$1.bin" /opt/fpvfw/brcm/$NAME && sync && printf %s /opt/fpvfw >$P ;;
*) sed -n 2,3p "$0"; exit 2 ;;
esac || exit 1
echo "fwload-$$" >/dev/kmsg
timeout 60 modprobe -r brcmfmac && sleep 2 && timeout 60 modprobe brcmfmac || exit 1
for i in $(seq 40); do
	sleep 1; for n in /sys/class/net/*; do [ "$(basename "$(readlink -f $n/device/driver 2>/dev/null)")" = brcmfmac ] && [ $i -ge 4 ] && break 2; done
done
dmesg | sed -n "/fwload-$$/,\$p" | grep -i brcmf
