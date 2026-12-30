#!/bin/sh
# platform: host-agnostic
# usage: live.sh URL   Runs in the live system booted from the ISO: installs
# spec: HYPERVISOR.md -- to /dev/vda, then adds what the tests need. tools/alpine-image.sh drives it
#   and waits for IMAGE-READY.
url=$1
cd /tmp
fail() { echo "IMAGE-FAILED $1"; tail -20 /tmp/log; poweroff; exit 1; }
wget -q "$url/answers" || fail "fetching the answers"
ERASE_DISKS=/dev/vda setup-alpine -e -f answers > log 2>&1 || fail setup-alpine
root=$(blkid | sed -n 's/^\(\/dev\/vda[0-9]*\):.*TYPE="ext4".*/\1/p' | tail -1)
boot=$(blkid | sed -n 's/^\(\/dev\/vda[0-9]*\):.*TYPE="ext4".*/\1/p' | head -1)
mount -t ext4 "$root" /mnt && mount -t ext4 "$boot" /mnt/boot || fail "mounting the new system"
mount --bind /dev /mnt/dev && mount -t proc proc /mnt/proc || fail "mounting /dev and /proc"
cp /etc/resolv.conf /mnt/etc/resolv.conf
mkdir -p /mnt/work /mnt/root/.ssh
for f in disk-read disk-write disk-reread net-out net-real compile; do
    wget -q -O /mnt/work/$f "$url/work/$f.sh" && chmod 755 /mnt/work/$f || fail "fetching $f"
done
wget -q -O /mnt/work/big.bin "$url/big.bin" && wget -q -O /mnt/work/lua.tar.gz "$url/lua.tar.gz" || fail "fetching files"
wget -q -O /mnt/root/.ssh/authorized_keys "$url/id_ed25519.pub" || fail "fetching the key"
chmod 700 /mnt/root/.ssh; chmod 600 /mnt/root/.ssh/authorized_keys
cat > /mnt/tmp/finish <<'END'
set -e
apk add build-base openssl
# Nothing may run on its own, or step the clock, during a measured run.
rc-update del crond default || true
ssh-keygen -A
sed -i 's/^#ttyS0::/ttyS0::/' /etc/inittab
grep -q '^ttyS0::' /etc/inittab
# tsc_early_khz: the dev guest's TSC (machdep.tsc.frequency 3500055000),
# which Linux cannot measure nested. no_timer_check: the check wants 4 ticks
# in 10 ms. On a busy host they come late, and a failed check panics the
# guest or leaves it without most of its interrupts (measured: 4 of 7 boots
# failed beside two busy processes, 0 of 7 with the argument).
sed -i 's/^default_kernel_opts="\(.*\)"/default_kernel_opts="\1 console=ttyS0 tsc_early_khz=3500055 no_timer_check"/' /etc/update-extlinux.conf
grep -q tsc_early_khz /etc/update-extlinux.conf
update-extlinux
grep -q tsc_early_khz /boot/extlinux.conf
END
chroot /mnt sh /tmp/finish > log 2>&1 || fail "finishing the new system"
rm /mnt/tmp/finish
chroot /mnt apk info -v 2>/dev/null | sort | sed 's/^/PKG /'
sync
umount /mnt/proc /mnt/dev /mnt/boot /mnt || fail unmounting
echo IMAGE-READY
poweroff
