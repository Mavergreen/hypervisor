#!/bin/sh
# platform: macOS-only -- drives 10.9 kext, QEMU, or bare-metal test host
# usage: tools/suite.sh   (on the host, or on the machine under test with HVF_TARGET=local)
# spec: HYPERVISOR.md -- "Run the suite": real-kext probe in the dev guest, the unload test, and a
#   check that the kext logged nothing but its load and unload lines.
set -eu
cd "$(dirname "$0")/.."
. tools/wired.sh
# spec: HYPERVISOR.md -- The kernel log outlives a run, so only lines since the last load count.
no_warnings() {
    warn=$(tools/on.sh "sudo dmesg | awk '/hvf: (loaded|HVFService started)/ { s = \"\"; next } /hvf:/ && !/(loaded|HVFService started|HVFService stopped)/ { s = s \$0 \"\\n\" } END { printf \"%s\", s }'" 2>/dev/null)
    [ -z "$warn" ] || { echo "suite: kext warnings:"; echo "$warn"; exit 1; }
}
out=$(tools/guesttest.sh test HVF_VMX_IMPL=real 2>&1) || true
echo "$out" | grep -E '^FAIL|FAILURE' || true
echo "$out" | tail -1 | grep -q '^ALL PASS' || { echo "suite: probe failed"; exit 1; }
no_warnings
tools/on.sh 'cd ~/hvf && sh tests/unload-busy.sh' 2>/dev/null | grep -q '^PASS' || { echo "suite: unload-busy failed"; exit 1; }
no_warnings
# spec: HYPERVISOR.md -- Guest memory must be unwired when a VM goes away.
wired_settle 2>/dev/null || exit 1
wired="vm_stat | awk '/Pages wired down/ { sub(/\\./, \"\", \$4); print \$4 }'"
for try in 1 2 3; do
    w=$(tools/on.sh "cd ~/hvf && $wired && ./probe/hvf_probe >/dev/null; sleep 1; $wired" 2>/dev/null | tr '\n' ' ')
    set -- $w
    rc=0; wired_check "${1:-}" "${2:-}" 100 $try || rc=$?
    case $rc in 0) break ;; 1) ;; *) echo "suite: guest memory left wired"; exit 1 ;; esac
done
wb=$(tools/on.sh 'sysctl -n kern.hvf.wired_bytes' 2>/dev/null)
[ "$wb" = 0 ] || { echo "suite: kern.hvf.wired_bytes=$wb after probe"; exit 1; }
only=$(tools/on.sh 'cd ~/hvf && sh tests/probe-only.sh' 2>/dev/null) || { echo "$only"; echo "suite: probe-only failed"; exit 1; }
no_warnings
tools/on.sh 'cd ~/hvf && sh tests/count-unload.sh' 2>/dev/null | grep -q '^PASS' || { echo "suite: count-unload failed"; exit 1; }
# spec: HYPERVISOR.md -- Last, because it puts lines in the kernel log on purpose.
began=$(date +%s)
flood=$(tools/on.sh 'cd ~/hvf && sh tests/log-flood.sh' 2>/dev/null | tail -1)
if [ -n "${HVF_FLOOD_WINDOW:-}" ]; then
    echo "$began $(date +%s)" >> "$HVF_FLOOD_WINDOW"
fi
case $flood in PASS*) ;; *) echo "suite: $flood"; exit 1 ;; esac
echo "SUITE PASS"
