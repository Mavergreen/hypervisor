#!/bin/sh
# platform: macOS-only -- drives 10.9 kext, QEMU, or bare-metal test host
# usage: tests/probe-only.sh   (on the machine under test, real kext loaded)
# spec: HYPERVISOR.md -- hvf_probe can run one test at a time, so that a first run on new hardware
#   takes one small step after another.
bad=0 n=0
ok() { n=$((n + 1)); [ "$2" = "$3" ] || { bad=$((bad + 1)); echo "$1: wanted $2, got $3"; }; }
P=./probe/hvf_probe O=/tmp/probe-only.out
names="skeleton prot32 regs long fpu irq kick mem count smp multivm wiredcap"
$P --only nosuch > $O 2>&1;         ok "an unknown name exits 2" 2 $?
# largemap requires a quiet host with more than 4 GiB available for wiring.
ok "and lists the names" "$names largemap" "$(sed -n 's/^tests: //p' $O)"
$P --only > $O 2>&1;                ok "no name exits 2" 2 $?
$P --nosuch > $O 2>&1;              ok "an unknown option exits 2" 2 $?
$P --risky nosuch > $O 2>&1;        ok "an unknown risky step exits 2" 2 $?
for t in $names; do
    $P --only $t > $O 2>&1;         ok "$t passes" "0 ALL PASS" "$? $(tail -1 $O)"
    others=$(echo $names | tr ' ' '\n' | grep -vx $t | while read o; do grep "^PASS: $o: " $O; done | wc -l | tr -d ' ')
    [ $t = skeleton ] || others=$((others + $(grep -c '^PASS: hv_vm_create$' $O)))
    ok "$t runs alone" 0 "$others"
done
$P --only regs 3 > $O 2>&1;         ok "a count works with a name" "ALL PASS (3 iterations)" "$(tail -1 $O)"
a=$(sysctl -n kern.hvf.entries); $P --fresh-dump > $O 2>&1; rc=$?; b=$(sysctl -n kern.hvf.entries)
ok "--fresh-dump works" 0 $rc
ok "and prints the VMCS" yes "$([ "$(grep -c '^vmcs ' $O)" -gt 50 ] && echo yes)"
ok "and never enters a guest" "$a" "$b"
[ $bad -eq 0 ] && echo "PROBE-ONLY PASS: $n cases" || { echo "PROBE-ONLY FAIL: $bad of $n"; exit 1; }
