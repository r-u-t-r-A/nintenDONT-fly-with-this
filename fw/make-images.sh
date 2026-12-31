#!/usr/bin/env bash
# bash fw/make-images.sh [STOCK]      makes phase7.bin and phase8.bin from your own copy of Broadcom's firmware
# STOCK: default is the file L4T Ubuntu installed. Nothing is loaded and /lib/firmware is only read.
# The images contain Broadcom's code: keep them to yourself, they must not go into git (.gitignore covers them).
set -eu; cd "$(dirname "$0")"; P=../fw-patch; STOCK=${1:-/lib/firmware/brcm/brcmfmac4356A3-pcie.bin}
[ -r "$STOCK" ] || { echo "cannot read $STOCK"; exit 1; }
python3 $P/tools/patch.py 7 "$STOCK" phase7.bin $P/prebuilt/phase7.patch 0x210000
python3 $P/tools/patch.py 8 "$STOCK" phase8.bin $P/prebuilt/phase8.patch 0x211800
sha256sum -c --quiet SHA256SUMS && echo "both images are identical to the tested ones"
