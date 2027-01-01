#!/usr/bin/env bash
# sudo bash station.sh      no arguments
# The receiver without its page, for the ground station on this console: its page (http://127.0.0.1:47900) says where the picture goes.
# "quit" from that page, or the end of this script, gives wifi back. Everything is fixed here because sudo lets this run without a password.
unset IF PORT KEEP_FW PAGE_ARGS; export NOPAGE=1
exec bash "$(cd "$(dirname "$0")" && pwd)/start.sh" -- --origin http://127.0.0.1:47900
