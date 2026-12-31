#!/bin/sh
# platform: macOS-only -- drives 10.9 kext, QEMU, or bare-metal test host
# usage: tests/fpu-soak.sh N   (in the dev guest, from the tree's top)
# spec: HYPERVISOR.md -- Another process's floating-point work must not be disturbed by a vcpu using
#   the same registers. Computes a reference with the kext unloaded, then runs
#   N probe iterations while the same computation repeats beside them.
work() { awk 'BEGIN { for (i = 1; i < 400000; i++) { s += sin(i) * sqrt(i); t = t * 0.999 + s / i } printf "%.17g %.17g\n", s, t }'; }
sudo kextunload -b dev.mavergreen.hypervisor 2>/dev/null
ref=$(work)
make load HVF_VMX_IMPL=real >/dev/null 2>&1 || { echo "FAIL: kext load"; exit 1; }
sudo ./probe/hvf_probe "$1" > /tmp/fpu-soak.out 2>&1 &
p=$!
n=0; bad=0
while sudo kill -0 $p 2>/dev/null; do    # sudo: the probe runs as root
    [ "$(work)" = "$ref" ] || bad=$((bad + 1))
    n=$((n + 1))
done
wait $p; rc=$?
grep -A1 '^FAIL' /tmp/fpu-soak.out
tail -1 /tmp/fpu-soak.out
echo "$n computations beside it, $bad wrong"
sudo dmesg | awk '/hvf: (loaded|HVFService started)/ { s = ""; next } /hvf:/ && !/(loaded|HVFService started|HVFService stopped)/ { s = s $0 "\n" } END { printf "%s", s }'
[ $rc -eq 0 ] && [ $bad -eq 0 ] && [ $n -ge 2 ] && echo "PASS: fpu soak" || { echo "FAIL: fpu soak"; exit 1; }
