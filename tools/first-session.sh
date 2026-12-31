#!/usr/bin/env bash
# First session on the Switch: collect wifi chip / driver / firmware facts.
#
#   sudo bash first-session.sh              full run (recommended)
#   sudo bash first-session.sh --no-probe   skip the firmware GET queries
#
# Changes nothing on the console: no installs, no module reloads, no wifi
# settings, no chip memory access. It writes only a temporary directory and one
# tarball, switch-wifi-first-session-<time>.tar.gz, in your home directory.
# The probe step sends only GET queries to the wifi firmware, of the kind the
# driver itself sends at start-up.
# MAC addresses, SSIDs and serial numbers are masked in everything it saves.
#
# It deliberately does NOT read /sys/kernel/debug/pcie: reading some files there
# (secondary_bus_reset, apply_*) performs the action.

set -u
export LC_ALL=C PATH="$PATH:/usr/sbin:/sbin"

PROBE=1
for a in "$@"; do
	case "$a" in
	--no-probe) PROBE=0 ;;
	*) echo "usage: sudo bash $0 [--no-probe]"; exit 2 ;;
	esac
done

EXP_FW=32a16e7b4391ccd248d3677c17cde940f398aaaaa6163571fcbff2bbee026ade
EXP_NVRAM=89abb8c236dca64e0cbfa79e9b3937c8b6b93230532ea174032831bae45d6f0c
EXP_KREL=4.9.140-l4t
FWNAME=brcmfmac4356A3-pcie

STAMP=$(date +%Y%m%d-%H%M%S)
NAME=switch-wifi-first-session-$STAMP
TMP=$(mktemp -d) || exit 1
trap 'rm -rf "$TMP"' EXIT
OUT=$TMP/$NAME
mkdir -p "$OUT/files"

USERNAME=${SUDO_USER:-$(id -un)}
DEST=$(getent passwd "$USERNAME" | cut -d: -f6)
[ -d "$DEST" ] || DEST=$PWD

[ "$(id -u)" = 0 ] || echo "WARNING: not root. dmesg, PCI link state and the firmware queries will be missing. Better: sudo bash $0"

mask() {
	sed -E \
		-e 's/([0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}/XX:XX:XX:XX:XX:XX/g' \
		-e 's/(ssid[ :=]+).*/\1<masked>/I' \
		-e 's/(Connected to ).*/\1<masked>/' \
		-e 's/(serial(no|_?number)?[=: ]+)[^ ]+/\1<masked>/Ig'
}

# run <file> <command...>: append the command and its output to a section file
run() {
	local f=$OUT/$1; shift
	{
		echo "\$ $*"
		timeout 20 "$@" 2>&1
		echo "[exit $?]"
		echo
	} | mask >>"$f"
}
# sh_run <file> <shell text>
sh_run() { local f=$1; shift; run "$f" bash -c "$*"; }

echo "1/7 system"
run 01-system.txt uname -srvmo
sh_run 01-system.txt 'cat /etc/os-release /etc/switchroot_version.conf'
sh_run 01-system.txt 'tr "\0" "\n" </proc/device-tree/model; echo; tr "\0" "\n" </proc/device-tree/compatible'
run 01-system.txt cat /proc/cmdline
sh_run 01-system.txt 'uptime; free -m; df -h / ; nproc'
sh_run 01-system.txt 'cat /proc/sys/kernel/tainted'
sh_run 01-system.txt "dpkg-query -W -f '\${Package} \${Version} \${Status}\n' switch-bsp switch-l4t-configs nintendo-switch-meta 'nvidia-bsp-*' linux-firmware iw libnl-3-dev libnl-genl-3-dev build-essential openssh-server"
sh_run 01-system.txt 'command -v iw nmcli lspci ethtool gcc make python3 xxd sshd arm-none-eabi-gcc'

echo "2/7 PCI"
if command -v lspci >/dev/null; then
	run 02-pci.txt lspci -nn
	run 02-pci.txt lspci -tv
	run 02-pci.txt lspci -nnvv
fi
WIFI=""
for d in /sys/bus/pci/devices/*; do
	[ "$(cat "$d/vendor" 2>/dev/null)" = 0x14e4 ] && WIFI=$d
done
if [ -n "$WIFI" ]; then
	sh_run 02-pci.txt "cd $WIFI && echo $WIFI && readlink -f . && grep -H . vendor device subsystem_vendor subsystem_device class revision irq enable power/control power/runtime_status 2>&1; readlink driver; echo 'resource table (start end flags; line 1=BAR0 registers, line 3=BAR2 chip RAM):'; cat resource; ls -la resource*"
else
	echo "no Broadcom (14e4) PCI device found" >>"$OUT/02-pci.txt"
fi
sh_run 02-pci.txt 'grep -i -e pci -e 14e4 /proc/iomem'
sh_run 02-pci.txt 'grep -i -e pci -e brcm -e CPU0 /proc/interrupts'
sh_run 02-pci.txt 'cat /sys/module/pcie_aspm/parameters/policy'
sh_run 02-pci.txt 'for n in $(find /proc/device-tree/ -maxdepth 3 -path "*pcie@*" -name "pci@*"); do echo "$n"; echo -n " status "; tr "\0" " " <$n/status; echo; echo -n " num-lanes "; od -An -tx1 $n/nvidia,num-lanes; ls $n; ls $n/brcmf 2>/dev/null; done'

echo "3/7 kernel log and driver"
sh_run 03-driver.txt 'dmesg | grep -i -e brcm -e "firmware" -e pcie -e "pci 0" -e bluetooth -e hci -e bcm -e cfg80211 | tail -400'
sh_run 03-driver.txt 'journalctl -k -b --no-pager 2>/dev/null | grep -i -e brcmf -e tegra-pcie -e INITRAMFS | cut -d" " -f1-3,5- | tail -200'
run 03-driver.txt modinfo brcmfmac
sh_run 03-driver.txt 'lsmod | grep -i -e brcm -e cfg80211 -e bt -e hci -e Module'
sh_run 03-driver.txt 'grep -rH . /sys/module/brcmfmac/parameters /sys/module/firmware_class/parameters 2>&1'
sh_run 03-driver.txt 'cat /sys/class/firmware/timeout'
sh_run 03-driver.txt 'grep -rnI -i -e brcm -e firmware_class /etc/modprobe.d /lib/modprobe.d /etc/modules /etc/modules-load.d 2>/dev/null'
sh_run 03-driver.txt 'ls -la /sys/kernel/debug/brcmfmac /sys/kernel/debug/ieee80211 2>&1'

echo "4/7 kernel config"
if [ -r /proc/config.gz ]; then
	zcat /proc/config.gz >"$OUT/files/kernel-config" 2>/dev/null
	sh_run 04-config.txt "grep -E 'BRCM|BCMDHD|EXTRA_FIRMWARE|FW_LOADER|MODULE_SIG|MODULE_UNLOAD|MODVERSIONS|DEVMEM|CFG80211|PCIEASPM|LOCALVERSION|BT_HCIUART' '$OUT/files/kernel-config'"
else
	echo "/proc/config.gz missing" >"$OUT/04-config.txt"
fi

echo "5/7 firmware files"
sh_run 05-firmware.txt 'ls -ld /lib /lib/firmware /lib/firmware/brcm; ls -la /lib/firmware/brcm | grep -i 4356'
sh_run 05-firmware.txt "find /lib/firmware /vendor/firmware /system/etc/firmware /lib/firmware/updates /lib/firmware/$(uname -r) \( -iname '*4356*' \) \( -type f -o -type l \) 2>/dev/null | sort -u | xargs -r -d '\\n' sha256sum"
KO=$(modinfo -n brcmfmac 2>/dev/null)
sh_run 05-firmware.txt "sha256sum '$KO' /opt/switchroot/modules.tar.gz /opt/switchroot/bootstack/uImage"
sh_run 05-firmware.txt "tail -c 400 /lib/firmware/brcm/$FWNAME.bin | strings"
[ -f "$KO" ] && cp "$KO" "$OUT/files/"
[ -f /lib/firmware/brcm/$FWNAME.bin ] && cp /lib/firmware/brcm/$FWNAME.bin "$OUT/files/"
[ -f /lib/firmware/brcm/$FWNAME.txt ] && mask </lib/firmware/brcm/$FWNAME.txt >"$OUT/files/$FWNAME.masked.txt"

echo "6/7 wifi and bluetooth state"
IF=""
for n in /sys/class/net/*; do
	[ "$(basename "$(readlink -f "$n/device/driver" 2>/dev/null)")" = brcmfmac ] && IF=$(basename "$n") && break
done
echo "wifi interface: ${IF:-none}" >>"$OUT/06-wifi.txt"
if command -v iw >/dev/null; then
	run 06-wifi.txt iw --version
	run 06-wifi.txt iw reg get
	run 06-wifi.txt iw phy
	run 06-wifi.txt iw dev
	[ -n "$IF" ] && run 06-wifi.txt iw dev "$IF" link
else
	echo "iw is not installed (the Noble package list does not include it): sudo apt install iw" | tee -a "$OUT/06-wifi.txt"
	[ -n "$IF" ] && run 06-wifi.txt iwlist "$IF" channel
fi
[ -n "$IF" ] && command -v ethtool >/dev/null && run 06-wifi.txt ethtool -i "$IF"
sh_run 06-wifi.txt 'rfkill list'
sh_run 06-wifi.txt 'nmcli -t -f DEVICE,TYPE,STATE device'
sh_run 06-wifi.txt 'nmcli -t -f DEVICE,TYPE,STATE device | grep -c "ethernet:connected"; echo "^ connected wired interfaces (want 1 or more before reload tests)"'
sh_run 06-wifi.txt 'systemctl is-active NetworkManager wpa_supplicant bluetooth ssh'
sh_run 06-wifi.txt 'ls -l /sys/class/bluetooth; ls /sys/bus/serial/devices 2>/dev/null'

echo "7/7 firmware queries"
if [ $PROBE = 1 ] && [ "$(id -u)" = 0 ] && [ -n "$IF" ] && command -v python3 >/dev/null; then
	cat >"$TMP/probe.py" <<'PY'
# Read-only brcmfmac vendor-command client (nl80211, OUI 0x001018, subcmd 1).
import os, socket, struct, sys, time

def attr(t, d):
    return struct.pack("<HH", 4 + len(d), t) + d + b"\0" * (-len(d) % 4)

def attrs(b):
    o = 0
    while o + 4 <= len(b):
        l, t = struct.unpack_from("<HH", b, o)
        if l < 4:
            break
        yield t & 0x3FFF, b[o + 4:o + l]
        o += (l + 3) & ~3

class Nl:
    def __init__(self):
        self.s = socket.socket(socket.AF_NETLINK, socket.SOCK_RAW, 16)
        self.s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1 << 18)
        self.s.bind((0, 0))
        self.s.settimeout(6)
        self.seq = int(time.time()) & 0xFFFFFF
        self.fam = 16
        r = self.req(3, attr(2, b"nl80211\0"), ver=1)      # CTRL_CMD_GETFAMILY
        self.fam = next(struct.unpack("<H", v)[0] for m in r for t, v in attrs(m) if t == 1)

    def req(self, cmd, body, ver=0):
        self.seq += 1
        p = struct.pack("<BBH", cmd, ver, 0) + body
        self.s.send(struct.pack("<IHHII", 16 + len(p), self.fam, 5, self.seq, 0) + p)
        out = []
        while True:
            b = self.s.recv(1 << 17)
            o = 0
            while o + 16 <= len(b):
                l, t, f, q, _ = struct.unpack_from("<IHHII", b, o)
                m = b[o + 16:o + l]
                o += (l + 3) & ~3
                if q != self.seq:
                    continue
                if t == 2:                                  # ack or error
                    e = struct.unpack_from("<i", m)[0]
                    if e:
                        raise OSError(-e, "netlink error %d" % e)
                    return out
                out.append(m[4:])

def parse(msgs):
    data = b""
    for m in msgs:                                          # one message per 3840 bytes
        for t, v in attrs(m):
            if t == 197:                                    # NL80211_ATTR_VENDOR_DATA
                d = dict(attrs(v))
                data += d[2][:struct.unpack("<H", d[1])[0]]
    return data

def get(nl, ifindex, cmd, data, n):
    hdr = struct.pack("<IiIII", cmd, n, 20, 0, 0x14E46C77)  # set=0: GET only
    body = (attr(3, struct.pack("<I", ifindex)) + attr(195, struct.pack("<I", 0x001018))
            + attr(196, struct.pack("<I", 1)) + attr(197, hdr + data))
    return parse(nl.req(103, body))

if __name__ == "__main__":
    nl = Nl()
    print("nl80211 family id", nl.fam)
    idx = socket.if_nametoindex(sys.argv[1])
    def var(name):
        return name + b"\0"
    tests = [("magic (expect 0x14e46c77)", 0, b"\0" * 4, 4, "u32"),
             ("ioctl version", 1, b"\0" * 4, 4, "u32"),
             ("revinfo", 98, b"\0" * 68, 68, "u32"),
             ("ver", 262, var(b"ver"), 256, "str"),
             ("cap", 262, var(b"cap"), 1024, "str"),
             ("chanspec", 262, var(b"chanspec"), 12, "u32"),
             ("ver, 4096-byte buffer", 262, var(b"ver"), 4096, "len"),
             ("ver, 8192-byte buffer", 262, var(b"ver"), 8192, "len"),
             ("unknown command 0x7ff0 (error expected)", 0x7FF0, b"\0" * 4, 4, "u32")]
    names = ("vendorid deviceid radiorev chiprev corerev boardid boardvendor boardrev driverrev "
             "ucoderev bus chipnum phytype phyrev anarev chippkg nvramrev").split()
    for name, cmd, data, n, kind in tests:
        t0 = time.time()
        try:
            r = get(nl, idx, cmd, data, n)
        except OSError as e:
            print("%s: errno %s (a firmware status -N arrives as errno N) %s" % (name, e.errno, e))
            if isinstance(e, socket.timeout):
                break
            continue
        ms = (time.time() - t0) * 1000
        if name == "revinfo":
            v = struct.unpack("<%dI" % (len(r) // 4), r[:len(r) // 4 * 4])
            print("revinfo:", " ".join("%s=0x%x" % x for x in zip(names, v)))
        elif kind == "u32":
            print("%s: %s" % (name, " ".join("0x%08x" % x for x in struct.unpack("<%dI" % (len(r) // 4), r))))
        elif kind == "str":
            print("%s: %s" % (name, r.split(b"\0")[0].decode("latin1").strip()))
        else:
            print("%s: got %d bytes, text ok %s" % (name, len(r), b"7.35" in r[:256]))
        print("   %.1f ms" % ms)
PY
	run 07-firmware-query.txt python3 -I "$TMP/probe.py" "$IF"
	sh_run 07-firmware-query.txt 'dmesg | grep -i brcmf | tail -20'
else
	echo "skipped (needs root, a brcmfmac interface and python3; or --no-probe given)" >"$OUT/07-firmware-query.txt"
fi

# ---- summary ---------------------------------------------------------------
{
	ok() { if [ "$2" = "$3" ]; then echo "OK    $1: $2"; else echo "DIFF  $1: got '$2', expected '$3'"; fi; }
	ok "kernel release" "$(uname -r)" "$EXP_KREL"
	ok "firmware sha256" "$(sha256sum /lib/firmware/brcm/$FWNAME.bin 2>/dev/null | cut -d' ' -f1)" "$EXP_FW"
	# The boot script rewrites macaddr=, so put the shipped value back before hashing.
	ok "nvram sha256 (MAC normalised)" "$(sed 's/macaddr=.*/macaddr=00:90:4c:1a:a0:01/' /lib/firmware/brcm/$FWNAME.txt 2>/dev/null | sha256sum | cut -d' ' -f1)" "$EXP_NVRAM"
	ok "chip" "$([ -n "$WIFI" ] && cat "$WIFI/vendor" "$WIFI/device" | tr '\n' ' ' | sed 's/ $//')" "0x14e4 0x43ec"
	ok "driver bound" "$([ -n "$WIFI" ] && basename "$(readlink -f "$WIFI/driver")")" "brcmfmac"
	echo "switch-bsp: $(dpkg-query -W -f '${Version}' switch-bsp 2>/dev/null)"
	echo "running firmware: $(dmesg 2>/dev/null | grep -o 'Firmware version = .*' | tail -1 | mask)"
	echo "PCIe link: $(lspci -vv -d 14e4: 2>/dev/null | grep -E 'LnkCap:|LnkSta:' | tr -s ' \t' ' ' | tr '\n' ';')"
	grep -E '^(magic|revinfo|ver|unknown)' "$OUT/07-firmware-query.txt"
} >"$OUT/00-summary.txt" 2>&1

TAR=$DEST/$NAME.tar.gz
tar -C "$TMP" -czf "$TAR" "$NAME" || { echo "could not write $TAR"; exit 1; }
chown "$USERNAME": "$TAR" 2>/dev/null

echo
cat "$OUT/00-summary.txt"
echo
echo "Saved: $TAR"
echo "Copy that one file back to the laptop."
