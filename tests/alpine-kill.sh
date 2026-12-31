#!/bin/sh
# platform: macOS-only -- drives 10.9 kext, QEMU, or bare-metal test host
# usage: tests/alpine-kill.sh   (on the host)
# spec: HYPERVISOR.md -- QEMU killed with SIGKILL while the test image is writing to its disk: the
#   process must go, its wired pages must return, and the kext must unload and
#   load again. Then a full workload pass must match the reference.
set -eu
cd "$(dirname "$0")/.."
. tools/wired.sh
R=/private/var/tmp/hvf-alpine-run
on() { tools/alpine.sh on hvf "$1"; }
wired() { on "vm_stat | awk '/Pages wired down/ { sub(/\\./, \"\", \$4); print \$4 }'"; }
job= mine=
trap '[ -z "$mine" ] || tools/alpine.sh kill hvf || true; [ -z "$job" ] || kill $job 2>/dev/null || true' EXIT
fail() { echo "FAIL: $*"; exit 1; }

wired_settle 2>/dev/null || exit 1
for try in 1 2 3; do
    before=$(wired)
    rc=0; tools/alpine.sh up hvf || rc=$?
    [ $rc -eq 3 ] || mine=1     # a guest that was there before is not ours to stop
    [ $rc -eq 0 ] || fail "it did not come up"
    # spec: HYPERVISOR.md -- Again and again: on a fast machine one is over before anyone looks.
    tools/alpine.sh ssh hvf 'while /work/disk-write; do :; done' > /dev/null 2>&1 < /dev/null & job=$!
    n=0
    until size=$(tools/alpine.sh ssh hvf 'pgrep -f /work/disk-write > /dev/null && [ -s /root/w ] && wc -c < /root/w' < /dev/null); do
        n=$((n + 1)); [ $n -le 20 ] || fail "disk-write never started writing"
    done
    during=$(wired)
    # spec: HYPERVISOR.md -- The guest may finish between the look and the kill, so the kill looks too.
    on "p=\$(cat $R/pid0); ps -o command= -p \$p | grep -q qemu-system || exit 1
        sudo -n kill -9 \$p; n=0
        while sudo -n kill -0 \$p 2>/dev/null; do
            n=\$((n + 1)); [ \$n -le 20 ] || exit 2; sleep 0.1; done" ||
        fail "QEMU was not running, or was still there 2 s after SIGKILL (status $?)"
    rc=0; wait $job || rc=$?; job=
    [ $rc -ne 0 ] || fail "disk-write had finished before the kill"
    sleep 2
    after=$(wired)
    echo "killed with $size bytes written; wired pages: $before before, $during running, $after after"
    [ $((during - before)) -ge 10000 ] || fail "the guest's memory never showed as wired"
    rc=0; wired_check "$before" "$after" 200 $try || rc=$?
    case $rc in 0) break ;; 1) ;; *) fail "wired pages did not come back" ;; esac
done
mine=
on 'sudo -n kextunload -b dev.mavergreen.hypervisor' || fail "the kext would not unload"
on 'cd ~/hvf && make load HVF_VMX_IMPL=real > /dev/null 2>&1' || fail "the kext would not load again"
sh tests/alpine-work.sh hvf || fail "the workloads after the kill"
echo "PASS: killed during disk-write"
