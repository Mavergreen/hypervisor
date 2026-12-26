#!/bin/sh
# usage: tools/suite.sh   (on the host)
# "Run the suite": real-kext probe in the dev guest, the unload test, and a
# check that the kext logged nothing but its load and unload lines.
set -eu
cd "$(dirname "$0")/.."
# The kernel log outlives a run, so only lines since the last load count.
no_warnings() {
    warn=$(tools/devvm.sh ssh "sudo dmesg | awk '/hvf: loaded/ { s = \"\"; next } /hvf:/ && !/loaded/ { s = s \$0 \"\\n\" } END { printf \"%s\", s }'" 2>/dev/null)
    [ -z "$warn" ] || { echo "suite: kext warnings:"; echo "$warn"; exit 1; }
}
out=$(tools/guesttest.sh test HVF_VMX_IMPL=real 2>&1) || true
echo "$out" | grep -E '^FAIL|FAILURE' || true
echo "$out" | tail -1 | grep -q '^ALL PASS' || { echo "suite: probe failed"; exit 1; }
no_warnings
tools/devvm.sh ssh 'cd ~/hvf && sh tests/unload-busy.sh' 2>/dev/null | grep -q '^PASS' || { echo "suite: unload-busy failed"; exit 1; }
no_warnings
# Guest memory must be unwired when a VM goes away. A leak shows every time;
# the kernel's own one-off growth does not, so only a third miss in a row fails.
wired="vm_stat | awk '/Pages wired down/ { sub(/\\./, \"\", \$4); print \$4 }'"
for try in 1 2 3; do
    w=$(tools/devvm.sh ssh "cd ~/hvf && $wired && sudo ./probe/hvf_probe >/dev/null; sleep 1; $wired" 2>/dev/null | tr '\n' ' ')
    set -- $w
    d=$(( $2 - $1 )); [ $d -ge 0 ] || d=$(( -d ))
    [ $d -gt 100 ] || break
    echo "suite: wired pages went from $1 to $2 over probe run $try"
    [ $try -lt 3 ] || exit 1
done
no_warnings
tools/devvm.sh ssh 'cd ~/hvf && sh tests/count-unload.sh' 2>/dev/null | grep -q '^PASS' || { echo "suite: count-unload failed"; exit 1; }
# Last, because it puts lines in the kernel log on purpose.
flood=$(tools/devvm.sh ssh 'cd ~/hvf && sh tests/log-flood.sh' 2>/dev/null | tail -1)
case $flood in PASS*) ;; *) echo "suite: $flood"; exit 1 ;; esac
echo "SUITE PASS"
