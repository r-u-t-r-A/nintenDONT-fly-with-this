#!/usr/bin/env bash
# On the PC: waits (10 min) for the Switch on a USB-C cable and gives the PC's end 192.168.55.100. The Switch is then 192.168.55.1.
# Makes one NetworkManager connection, "switch-usb": no route, no DNS through it. Remove: nmcli connection delete switch-usb
swif() { for q in /sys/class/net/*; do [ "$(cat "$(readlink -f "$q/device")/../idVendor" 2>/dev/null)" = 0955 ] && basename "$q"; done | tail -1; }
for i in $(seq 600); do [ -n "$(swif)" ] && break; sleep 1; done; sleep 4; IF=$(swif)
[ -n "$IF" ] || { echo "no Switch on USB within 10 minutes"; exit 1; }
nmcli -t -f NAME connection show | grep -qx switch-usb && nmcli connection delete switch-usb >/dev/null
nmcli connection add type ethernet con-name switch-usb ifname "$IF" ipv4.method manual ipv4.addresses 192.168.55.100/24 ipv4.never-default yes ipv6.method link-local connection.autoconnect yes >/dev/null && nmcli connection up switch-usb >/dev/null || exit 1
for i in $(seq 20); do ping -c1 -W1 192.168.55.1 >/dev/null && { echo "the Switch answers on 192.168.55.1 ($IF)"; exit 0; }; sleep 1; done; echo "no answer from 192.168.55.1"; exit 1
