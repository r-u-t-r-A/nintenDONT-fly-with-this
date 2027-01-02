#!/bin/bash
# mutants.sh STOCK: does the model notice? Each fault put into phase8.c on purpose must make its case fail.
cd "$(dirname "$0")/.."; t=$(mktemp -d); bad=0
try() { # name, sed, case
  mkdir -p $t/src; cp src/* $t/src/; sed -i "$2" $t/src/phase8.c; cmp -s src/phase8.c $t/src/phase8.c && { echo "no change: $1"; bad=1; return; }
  arm-none-eabi-gcc -mcpu=cortex-r4 -mthumb -Os -fno-caller-saves -w -ffreestanding -fno-builtin -fno-pic -ffunction-sections -mno-unaligned-access -nostdlib -T $t/src/patch.ld -Wl,--defsym=PATCH_BASE=0x20E7E0 -Wl,--defsym=PATCH_END=0x211800 -Wl,--build-id=none -o $t/p.elf $t/src/phase8.c && arm-none-eabi-objcopy -O binary $t/p.elf $t/p.bin && python3 tools/patch.py 8 "$STOCK" $t/i.bin $t/p.bin 0x211800 >/dev/null
  if timeout 50 model/sim $t/i.bin op=17 $3 >$t/out 2>&1; then echo "NOT NOTICED: $1"; bad=1; else echo "noticed: $1 | $(grep -m1 -E 'FAULT|tick|not |stalls$|given' $t/out | cut -c1-110)"; fi; }
STOCK=$1
TAIL="total=49792 v0=69146 order=2 fs=25.66 batch=16 over=0 win=450 limit_ms=1000 host_us=20 thr=33 rd=150 wr=50 make=1.1"; SLOW="total=39680 v0=40431 order=2 fs=24.01 batch=2 over=1 win=350 limit_ms=1000 host_us=100 thr=33 rd=150 wr=50 make=1.16"
try "frames go beyond the 4 MB" 's/#define BUF_FRAMES 32768u/#define BUF_FRAMES 4194304u/' "total=65536"
try "half the memory used twice" 's/#define BUF_FRAMES 32768u/#define BUF_FRAMES 16384u/' "total=65536 host_us=15000"
try "the stop of a run is not noted" 's/START(w, w->a.turns)\[1\] = w->now/w->now/' "total=65536"
try "start noted a run late" 's/    n\[0\] = r->vb;/    n[0] = r->vb + 100;/' "total=65536"
try "stop flag ignored" 's/k = w->halt ? 1 :/k = 0 ? 1 :/' "total=262144 halt_at=100000 why=1"
try "old stop flag not cleared" 's/w->now = w->gone = w->halt = 0;/w->now = w->gone = 0;/' "total=65536"
try "no time limit" 's/now > end - 1 ? 2 : 0;/0;/' "total=262144 limit_ms=50 why=2"
try "no 28-byte frame at the end" 's/            make(p, 14);/            make(p, 60);/' "total=65536"
try "a frame counted while half made is taken as sent" 's/full = made - (over \&\& D16(p, 0x410));/full = made + 2;/' "total=65536"
try "recorder not caught when it overtakes" 's/lead < 8 \* (w->q.g.q.timeout - 225)/lead < -9999/' "total=262144 slow_at=100000 slow_for=3000"
try "a resting recorder's next start counts as recorded" 's/if (!r.stall)      .*/if (1)/' "$TAIL"
try "started with its stop before its start" 's/if (r->vb >= r->vend)   .*/if (0)/' "total=10240 v0=1470 stalls=0"
try "a refused recording asks for all frames" 's/w->q.total = 128;/;/' "total=32768 gain=8 pass=1"
try "runs not checked" 's/                i = 0;/                ;/' "total=262144 nr=1 status=2"
try "the recorder is stopped too late" 's/lead < 8 \* (w->q.g.q.timeout - 225)/lead < 2 * w->q.g.q.timeout - 300/' "$SLOW"
rm -r $t; exit $bad
