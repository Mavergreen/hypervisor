#!/bin/sh
# platform: macOS-only -- drives 10.9 kext, QEMU, or bare-metal test host
# usage: tests/log-flood.sh   (in the dev guest, from the tree's top; reloads the kext)
# spec: HYPERVISOR.md -- A client whose entries all fail must not fill the kernel log: at most about
#   one line a second, and at least one, so the failure is still reported.
#   Counted from the kext's own load line: the log is a ring, so a count taken
#   before and after can shrink.
make unload load HVF_VMX_IMPL=real >/dev/null 2>&1
lines() { sudo dmesg | awk '/hvf: (loaded|HVFService started)/ { n = 0; next } /hvf:.*VMLAUNCH failed/ { n++ } END { print n + 0 }'; }
s=$(date +%s)
sudo ./probe/hvf_probe --bad-entries 500 || { echo "FAIL: log flood: entries were not refused"; exit 1; }
n=$(lines); max=$(( $(date +%s) - s + 2 ))
[ $n -ge 1 ] && [ $n -le $max ] && echo "PASS: 500 failed entries logged $n lines" ||
    { echo "FAIL: 500 failed entries logged $n lines, at most $max expected"; exit 1; }
