#!/bin/sh
# usage: tests/ioctl-alloc.sh   (on the machine under test, from the tree's top)
# Does the kext allocate kernel memory while a guest runs? Counts, with
# dtrace, kalloc and zalloc inside its ioctls for a minute of disk and
# compile load. For when zones grew and the question is whose they are.
export HVF_TARGET=local
O=/tmp/ioctl-alloc.out
rc=0; sh tools/alpine.sh up hvf || rc=$?
[ $rc -eq 3 ] || trap 'sh tools/alpine.sh kill hvf' EXIT
[ $rc -eq 0 ] || { echo "FAIL: Alpine did not come up"; exit 1; }
(while sh tools/alpine.sh ssh hvf /work/disk-write; do :; done) > /dev/null 2>&1 < /dev/null &
sh tools/alpine.sh ssh hvf /work/compile > /dev/null 2>&1 < /dev/null &
sleep 5
sudo dtrace -q -x dynvarsize=64m -n '
    fbt:com.schmonz.hvf:hvf_ioctl:entry { self->in = 1; @c = count(); }
    fbt:com.schmonz.hvf:hvf_ioctl:return { self->in = 0; }
    fbt::kalloc_canblock:entry, fbt::zalloc_canblock:entry /self->in/ { @a = count(); @w[stack(6)] = count(); }
    tick-60s { exit(0); }
    END { printa("ioctls %@d\n", @c); printa("allocations %@d\n", @a); printa(@w); }' > $O 2>&1
c=$(awk '$1 == "ioctls" { print $2 }' $O) a=$(awk '$1 == "allocations" { print $2 }' $O)
[ "${c:-0}" -gt 1000 ] && [ "${a:-0}" -eq 0 ] && echo "PASS: $c ioctls in 60 s, no kalloc or zalloc inside them" ||
    { cat $O; echo "FAIL: ${c:-no} ioctls, ${a:-0} allocations inside them"; exit 1; }
