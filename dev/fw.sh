#!/usr/bin/env bash
# Firmware: build, check, upload. Stops at the first thing that is wrong; a new image never reaches the console unchecked.
. "$(dirname "$0")/env.sh"; set -eu; cd "$S/../fw-patch"
make -j4 verify || { echo "NOT uploaded, see fw-patch/build/verify-*.txt"; exit 1; }
[ "$(stat -c %s build/phase8.patch)" -le 10432 ] || { echo "NOT uploaded: the patch runs into its own work area"; exit 1; }
scp -qF "$C" build/brcmfmac4356A3-pcie.phase8.bin "switch:$SWDIR/fw/phase8.bin"
$SW "cd $SWDIR/fw; grep -v phase8 SHA256SUMS >s.tmp; sha256sum phase8.bin >>s.tmp; mv s.tmp SHA256SUMS; sync; tail -1 SHA256SUMS"
