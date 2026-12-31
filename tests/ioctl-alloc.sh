#!/bin/sh
# platform: macOS-only -- drives 10.9 kext, QEMU, or bare-metal test host
# usage: tests/ioctl-alloc.sh   (on the machine under test, from the tree's top)
# spec: HYPERVISOR.md -- Does the kext allocate kernel memory while a guest runs? Counts, with
#   dtrace, kalloc and zalloc inside its ioctls for a minute of disk and
#   compile load. For when zones grew and the question is whose they are.
export HVF_TARGET=local
O=/tmp/ioctl-alloc.out
rc=0; sh tools/alpine.sh up hvf || rc=$?
[ $rc -eq 3 ] || trap 'sh tools/alpine.sh kill hvf' EXIT
[ $rc -eq 0 ] || { echo "FAIL: Alpine did not come up"; exit 1; }
(while sh tools/alpine.sh ssh hvf /work/disk-write; do :; done) > /dev/null 2>&1 < /dev/null &
sh tools/alpine.sh ssh hvf /work/compile > /dev/null 2>&1 < /dev/null &
sleep 5
# spec: HYPERVISOR.md -- hvf_ioctl is static and dtrace does not see it. spec_ioctl calls it, and the
#   vcpu runs counted inside show that the window is the right one.
sudo dtrace -q -x dynvarsize=64m -n '
    fbt::spec_ioctl:entry /strstr(execname, "qemu") != NULL/ { self->in = 1; @c = count(); }
    fbt::spec_ioctl:return { self->in = 0; }
    fbt:dev.mavergreen.hypervisor:hvf_vmx_vcpu_run:entry /self->in/ { @r = count(); }
    fbt::kalloc_canblock:entry, fbt::zalloc_canblock:entry /self->in/ { @a = count(); @w[stack(6)] = count(); }
    tick-60s { exit(0); }
    END { printa("ioctls %@d\n", @c); printa("runs %@d\n", @r); printa("allocations %@d\n", @a); printa(@w); }' > $O 2>&1
n() { awk -v k=$1 '$1 == k { print $2 }' $O; }
c=$(n ioctls) r=$(n runs) a=$(n allocations)
[ "${r:-0}" -gt 1000 ] && [ "${a:-0}" -eq 0 ] && echo "PASS: $c ioctls in 60 s, $r of them vcpu runs, no kalloc or zalloc inside" ||
    { cat $O; echo "FAIL: ${c:-no} ioctls, ${r:-no} runs, ${a:-0} allocations inside"; exit 1; }
