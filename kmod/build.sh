#!/usr/bin/env bash
# Builds swdma.ko on the Switch. Again after every kernel update.
# L4T's kernel header package comes with x86-64 helper programs, which the Switch cannot run. So: a copy of the
# headers in ./hdr with those helpers rebuilt. The files under /usr/src stay as they are.
set -eu; cd "$(dirname "$0")"; V=$(uname -r); H=${H:-/usr/src/linux-headers-$V}; W="-w -fcommon -O1"
[ "$(uname -m)" = aarch64 ] || { echo "run this on the Switch"; exit 1; }
[ -d "$H" ] || { echo "no kernel headers in $H"; exit 1; }
[ "$(cat hdr/.for 2>/dev/null)" = "$V" ] || { rm -rf hdr; cp -a "$H" hdr
	gcc $W -o hdr/scripts/basic/fixdep hdr/scripts/basic/fixdep.c
	( cd hdr/scripts/mod; gcc $W -o mk_elfconfig mk_elfconfig.c; gcc $W -I. -o modpost modpost.c file2alias.c sumversion.c )
	( cd hdr/scripts/genksyms; cp -n parse.tab.c_shipped parse.tab.c; gcc $W -I. -o genksyms genksyms.c parse.tab.c lex.lex.c )
	echo "$V" >hdr/.for; }
make K="$PWD/hdr" KCFLAGS="-mno-outline-atomics -fno-stack-protector -Wno-error -w -fno-pie"
[ "$(modinfo -F vermagic swdma.ko | cut -d' ' -f1)" = "$V" ] && echo "built swdma.ko for $V"
