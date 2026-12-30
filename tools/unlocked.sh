#!/bin/sh
# platform: macOS-only -- drives 10.9 kext, QEMU, or bare-metal test host
# usage: tools/unlocked.sh   May the real kext be loaded on this machine? The
# spec: HYPERVISOR.md -- same rule as kext/src/hvf_lock.c, asked before anything is built.
F=/etc/hvf-metal-ok
sysctl -n machdep.cpu.features | tr ' ' '\n' | grep -qx VMM && exit 0
[ -f $F ] && [ ! -L $F ] && [ "$(stat -f %u $F)" = 0 ] && [ -z "$(find $F -perm +022)" ] &&
    [ "$(cat $F)" = "$(sysctl -n hw.model)" ] && exit 0
echo "this machine is not opened for the real kext ($F)" >&2
exit 1
