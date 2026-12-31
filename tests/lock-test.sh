#!/bin/sh
# platform: macOS-only -- drives 10.9 kext, QEMU, or bare-metal test host
# usage: tests/lock-test.sh   (in the dev guest, from the tree's top)
# spec: HYPERVISOR.md -- The real kext must refuse a machine nobody opened, however it is loaded.
#   Built with HVF_LOCK_TEST=1 it takes this virtual machine for a real one.
#   Leaves the ordinary real kext loaded and no lock file.
K=/tmp/hvf-lock/hvf.kext F=/etc/hvf-metal-ok
sysctl -n machdep.cpu.features | tr ' ' '\n' | grep -qx VMM || { echo "FAIL: only for a virtual machine"; exit 1; }
[ ! -e $F ] || { echo "FAIL: $F is there already"; exit 1; }
bad=0 n=0
ok() { n=$((n + 1)); [ "$2" = "$3" ] || { bad=$((bad + 1)); echo "$1: wanted $2, got $3"; }; }
put() { sudo rm -rf /tmp/hvf-lock; sudo mkdir /tmp/hvf-lock; sudo cp -R kext/hvf.kext /tmp/hvf-lock/; sudo chown -R root:wheel /tmp/hvf-lock; }
try() {         # loads directly, says whether it stayed, unloads
    sudo kextload $K > /dev/null 2>&1
    if kextstat | grep -q dev.mavergreen.hypervisor; then echo loaded; else echo refused; fi
    sudo kextunload -b dev.mavergreen.hypervisor > /dev/null 2>&1
}
# spec: HYPERVISOR.md -- The log is a 16 KB ring: a count of its lines need not grow.
last_line() { sudo dmesg | grep '^hvf: ' | tail -1 | cut -c1-31; }
trap 'sudo rm -rf $F /tmp/hvf-lock /tmp/hvf-lock-file; make unload load HVF_VMX_IMPL=real > /dev/null 2>&1' EXIT
sudo kextunload -b dev.mavergreen.hypervisor 2> /dev/null
model=$(sysctl -n hw.model)

make kext HVF_VMX_IMPL=real HVF_LOCK_TEST=1 > /dev/null 2>&1 || { echo "FAIL: build"; exit 1; }
put
ok "the log ends with something else" yes "$([ "$(last_line)" != "hvf: this machine is not opened" ] && echo yes)"
ok "no file" refused "$(try)"
ok "the reason is logged" "hvf: this machine is not opened " "$(last_line) "
echo Other1,1 | sudo tee $F > /dev/null;            ok "another model" refused "$(try)"
printf '%sx' "$model" | sudo tee $F > /dev/null;    ok "a longer name" refused "$(try)"
printf '%s' "$model" | cut -c1-5 | sudo tee $F > /dev/null; ok "a shorter name" refused "$(try)"
: | sudo tee $F > /dev/null;                        ok "an empty file" refused "$(try)"
echo "$model" | sudo tee $F > /dev/null
sudo chown "$(id -u)" $F;                           ok "not root's file" refused "$(try)"
sudo chown root $F; sudo chmod 666 $F;              ok "a file anyone can write" refused "$(try)"
sudo chmod 644 $F; sudo mv $F /tmp/hvf-lock-file; sudo ln -s /tmp/hvf-lock-file $F
ok "a symbolic link" refused "$(try)"
sudo rm $F; sudo mkdir $F;                          ok "a directory" refused "$(try)"
sudo rmdir $F
k() { sudo zprint | awk '/^kalloc\.(16|32|64|128|256) / { s += $7 } END { print s }'; }
a=$(k); i=0; while [ $i -lt 20 ]; do try > /dev/null; i=$((i + 1)); done; b=$(k)
ok "20 refusals leave no memory behind ($a to $b)" yes "$([ $((b - a)) -lt 400 ] && echo yes)"
echo "$model" | sudo tee $F > /dev/null;            ok "the right file" loaded "$(try)"
sudo kextload $K; sudo ./probe/hvf_probe > /tmp/lock-probe.out 2>&1
ok "and the probe passes" "ALL PASS" "$(tail -1 /tmp/lock-probe.out)"
sudo kextunload -b dev.mavergreen.hypervisor > /dev/null 2>&1
sudo rm $F
make kext HVF_VMX_IMPL=mock HVF_LOCK_TEST=1 > /dev/null 2>&1; put
ok "the mock needs no file" loaded "$(try)"
make kext HVF_VMX_IMPL=real > /dev/null 2>&1; put
ok "a virtual machine needs no file" loaded "$(try)"
[ $bad -eq 0 ] && echo "LOCK TEST PASS: $n cases" || { echo "LOCK TEST FAIL: $bad of $n"; exit 1; }
