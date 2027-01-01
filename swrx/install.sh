#!/usr/bin/env bash
# sudo bash install.sh            install to /opt/swrx, desktop icon, and the one no-password rule (start.sh and station.sh)
# sudo bash install.sh remove     take all of it away
set -eu; export LC_ALL=C; HERE=$(cd "$(dirname "$0")" && pwd); U=${SUDO_USER:?run with sudo}; [ "$U" != root ]; H=$(getent passwd "$U" | cut -d: -f6)
D=/opt/swrx; R=/etc/sudoers.d/swrx; A="$H/.local/share/applications/swrx.desktop"; I="$H/Desktop/swrx.desktop"
if [ "${1:-}" = remove ]; then rm -f "$R" "$A" "$I"; rm -rf "$D"; echo removed; exit; fi
FW="$HERE/../fw"; KO="$HERE/../kmod/swdma.ko"; [ -f "$FW/phase7.bin" ] || { echo "no firmware images: run fw/make-images.sh first"; exit 1; }
# root owns every file the rule can run
rm -rf "$D.new"; install -d -o root -g root -m 755 "$D.new" "$D.new/ui" "$D.new/fw"
install -o root -g root -m 755 "$HERE/swrx" "$HERE/start.sh" "$HERE/station.sh" "$D.new/"
install -o root -g root -m 644 "$HERE"/ui/* "$D.new/ui/"
install -o root -g root -m 644 "$FW/fwload.sh" "$FW/phase7.bin" "$FW/SHA256SUMS" "$D.new/fw/"
# straight into memory: firmware phase 8 and the swdma module, if it was built for this kernel. Without them phase 7 is used.
if [ -f "$FW/phase8.bin" ] && [ "$(modinfo -F vermagic "$KO" 2>/dev/null | cut -d' ' -f1)" = "$(uname -r)" ]; then install -o root -g root -m 644 "$FW/phase8.bin" "$KO" "$D.new/fw/"; else echo "no swdma.ko for this kernel: the slower way is used"; fi
rm -rf "$D"; mv "$D.new" "$D"
# "" = no arguments allowed
T=$(mktemp); echo "$U ALL=(root) NOPASSWD: $D/start.sh \"\", $D/station.sh \"\"" >"$T"; visudo -cqf "$T"; install -o root -g root -m 440 "$T" "$R"; rm -f "$T"; visudo -cqf "$R"
T=$(mktemp); cat >"$T" <<X
[Desktop Entry]
Type=Application
Name=FPV receiver
Comment=Analog 5.8 GHz video on the Switch's own wifi chip
Exec=sudo -n $D/start.sh
Icon=video-display
Terminal=false
Categories=AudioVideo;
X
chmod 644 "$T"; for f in "$A" "$I"; do runuser -u "$U" -- mkdir -p "$(dirname "$f")"; runuser -u "$U" -- install -m 755 "$T" "$f"; done; rm -f "$T"
echo installed
