#!/bin/sh
# usage: tests/qemu-kill.sh   (on the host)
# QEMU killed with SIGKILL in the middle of a Linux boot, at three different
# points: each time the process must go, the kext must unload and load again,
# and the next boot must reach its shell.
set -eu
cd "$(dirname "$0")/.."
for after in 3 8 15; do
    LIMIT=60 tests/qemu-linux.sh 1 >/dev/null 2>&1 &
    boot=$!
    sleep "$after"
    tools/devvm.sh ssh '
        p=$(cat ~/qemu/pid)
        ps -o command= -p $p | grep -q qemu-system || { echo "FAIL: QEMU was not running"; exit 1; }
        sudo kill -9 $p; n=0
        while sudo kill -0 $p 2>/dev/null; do
            n=$((n + 1)); [ $n -le 20 ] || { echo "FAIL: QEMU still there 2 s after SIGKILL"; exit 1; }
            sleep 0.1
        done
        sudo kextunload -b com.schmonz.hvf || { echo "FAIL: kext would not unload"; exit 1; }
        cd ~/hvf && make load HVF_VMX_IMPL=real >/dev/null 2>&1 || { echo "FAIL: kext would not load again"; exit 1; }
        ' 2>/dev/null || { wait $boot || true; echo "FAIL: killed after $after s"; exit 1; }
    wait $boot || true
    tests/qemu-linux.sh 1 | cut -c1-60 | sed "s/^PASS:/PASS: killed after $after s; next/"
done
