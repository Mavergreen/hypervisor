#!/bin/sh
# usage: tests/alpine-kill.sh   (on the host)
# QEMU killed with SIGKILL while the test image is writing to its disk: the
# process must go, its wired pages must return, and the kext must unload and
# load again. Then a full workload pass must match the reference.
set -eu
cd "$(dirname "$0")/.."
R=/private/var/tmp/hvf-alpine-run
on() { tools/alpine.sh on hvf "$1"; }
wired() { on "vm_stat | awk '/Pages wired down/ { sub(/\\./, \"\", \$4); print \$4 }'"; }
job=
trap 'tools/alpine.sh kill hvf || true; [ -z "$job" ] || kill $job 2>/dev/null || true' EXIT
fail() { echo "FAIL: $*"; exit 1; }

# A leak shows every time; the kernel's own one-off growth does not.
for try in 1 2 3; do
    before=$(wired)
    tools/alpine.sh up hvf
    tools/alpine.sh ssh hvf /work/disk-write > /dev/null 2>&1 < /dev/null & job=$!
    n=0
    until size=$(tools/alpine.sh ssh hvf 'pgrep -f /work/disk-write > /dev/null && [ -s /root/w ] && wc -c < /root/w' < /dev/null); do
        n=$((n + 1)); [ $n -le 20 ] || fail "disk-write never started writing"
    done
    during=$(wired)
    # The guest may finish between the look and the kill, so the kill looks too.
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
    [ $((after - before)) -gt 200 ] || break
    [ $try -lt 3 ] || fail "wired pages grew three times in a row"
done
on 'sudo -n kextunload -b com.schmonz.hvf' || fail "the kext would not unload"
on 'cd ~/hvf && make load HVF_VMX_IMPL=real > /dev/null 2>&1' || fail "the kext would not load again"
sh tests/alpine-work.sh hvf || fail "the workloads after the kill"
echo "PASS: killed during disk-write"
