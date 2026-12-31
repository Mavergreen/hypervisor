#!/bin/sh
# platform: macOS-only -- drives 10.9 kext, QEMU, or bare-metal test host
# usage: tests/count-unload.sh [N]   (in the dev guest, from the tree's top, kext built)
# spec: HYPERVISOR.md -- Reading the counters while the kext comes and goes N times (default 50) must
#   not crash the machine or keep the kext from unloading. Leaves it loaded.
n=${1:-50}
make load HVF_VMX_IMPL=real >/dev/null 2>&1     # sets up /tmp/hvf-load; harmless if loaded
( while :; do sysctl kern.hvf; done ) > /tmp/count-reads 2>/dev/null & r1=$!
( while :; do sysctl -n kern.hvf.exits; done ) >/dev/null 2>&1 & r2=$!
i=0; bad=0
while [ $i -lt "$n" ]; do
    sudo kextunload -b dev.mavergreen.hypervisor >/dev/null 2>&1 || bad=$((bad + 1))
    sudo kextload /tmp/hvf-load/hvf.kext >/dev/null 2>&1 || bad=$((bad + 1))
    i=$((i + 1))
done
kill $r1 $r2; wait 2>/dev/null
reads=$(grep -c 'kern.hvf.entries' /tmp/count-reads)
[ $bad -eq 0 ] && [ "$reads" -gt "$n" ] && echo "PASS: $n unloads and loads against $reads reads" ||
    { echo "FAIL: $bad of $((2 * n)) loads and unloads failed, $reads reads"; exit 1; }
