#!/usr/bin/env bash
# push.sh         stop the test receiver, copy what changed to the Switch, build there in the background
# push.sh wait    until that build is done; fails if it did
. "$(dirname "$0")/env.sh"
if [ "${1:-}" = wait ]; then timeout 170 $SW 'while pgrep -f "[b]ash swrx/build.sh" >/dev/null; do sleep .5; done; tail -3 /tmp/build.log | cut -c1-300' | tee /dev/stderr | grep -q "built swrx"; exit; fi
swsudo "bash $SWDIR/dev/run.sh stop" || true         # a build beside the running receiver starves
rsync -rc -e "ssh -F $C" --exclude .git --exclude build --exclude hdr --exclude venv --exclude '*.bin' --exclude '*.ko' --exclude '*.o' --exclude /swrx/swrx --exclude /swrx/hdzero/hdzrx --exclude /fw-patch/model/sim --exclude ssh.conf --exclude /fw/SHA256SUMS "$S/../" "switch:$SWDIR/"
$SW "cd $SWDIR; J=4 setsid bash swrx/build.sh >/tmp/build.log 2>&1 </dev/null &"
