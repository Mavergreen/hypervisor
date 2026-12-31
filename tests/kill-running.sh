#!/bin/sh
# platform: macOS-only -- drives 10.9 kext, QEMU, or bare-metal test host
# spec: HYPERVISOR.md -- A client killed while its vcpu is in the guest must die promptly, give its
#   guest memory back, and leave a kext that unloads. Run in the guest, from the
#   tree's top, as a user with passwordless sudo, with the real kext loaded.
#   Leaves the kext unloaded.
wired() { vm_stat | awk '/Pages wired down/ { sub(/\./, "", $4); print $4 }'; }
before=$(wired)
sudo sh -c 'echo $$ > /tmp/hvf-spin.pid; exec ./probe/hvf_probe --spin' > /tmp/hvf-spin.out &
sleep 1
pid=$(cat /tmp/hvf-spin.pid)
grep -q spinning /tmp/hvf-spin.out || { echo "FAIL: the probe did not start spinning"; sudo kill -9 "$pid"; exit 1; }
during=$(wired)
sudo kill -9 "$pid"
n=0
while sudo kill -0 "$pid" 2>/dev/null; do
    n=$((n + 1))
    [ $n -le 20 ] || { echo "FAIL: process still there 2 s after SIGKILL"; exit 1; }
    sleep 0.1
done
wait
sleep 1
after=$(wired)
echo "wired pages: $before before, $during while spinning, $after after"
[ $((during - before)) -ge 200 ] || { echo "FAIL: the guest memory never showed as wired"; exit 1; }
d=$((after - before)); [ $d -lt 0 ] && d=$((-d))
[ $d -le 100 ] || { echo "FAIL: wired pages did not come back"; exit 1; }
sudo kextunload -b dev.mavergreen.hypervisor || { echo "FAIL: kext would not unload"; exit 1; }
echo "PASS: killed while in the guest"
