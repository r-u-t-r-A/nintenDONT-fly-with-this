#!/usr/bin/env bash
# bash setup.sh      on the Switch, as your normal user: checks the console, then builds the firmware images,
# the kernel module and the receiver inside this folder. Changes nothing outside of it. Installing is a separate step.
set -eu; cd "$(dirname "$0")"
no() { echo "STOP: $*"; exit 1; }
[ "$(id -u)" != 0 ] || no "run this without sudo"
[ "$(uname -m)" = aarch64 ] || no "this is for the Switch itself"
grep -qsx 0x43ec /sys/bus/pci/devices/*/device || no "no BCM4356 wifi chip found"
for c in g++ make python3 chromium-browser nmcli; do command -v $c >/dev/null || no "$c is missing, see README.md"; done
echo "1/3 firmware images"; bash fw/make-images.sh
echo "2/3 kernel module"; bash kmod/build.sh >kmod/build.log 2>&1 || no "the module did not build, see kmod/build.log"
echo "3/3 receiver, a minute or two"; J=${J:-4} bash swrx/build.sh
echo; echo "All built. To install it with a desktop icon:   sudo bash swrx/install.sh"
