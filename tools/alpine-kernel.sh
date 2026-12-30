#!/bin/sh
# platform: macOS-only -- drives 10.9 kext, QEMU, or bare-metal test host
# usage: tools/alpine-kernel.sh ACCEL   (on the host; tcg or hvf)
# spec: HYPERVISOR.md -- Reads the installed image's own kernel, initramfs and kernel arguments out of
#   it and puts them beside it, for ALPINE_KARGS (tools/alpine.sh). Boots the
#   image to do so; does not change it. tools/alpine-image.sh runs this at its end.
set -eu
cd "$(dirname "$0")/.."
a=${1:?ACCEL} D=${ALPINE_DIR:-$HOME/vm-scratch/hvf-alpine}
unset ALPINE_KARGS
rc=0; tools/alpine.sh up $a || rc=$?
[ $rc -eq 3 ] || trap 'tools/alpine.sh kill $a' EXIT
[ $rc -eq 0 ] || exit 1
for f in vmlinuz-virt initramfs-virt; do
    tools/alpine.sh ssh $a cat /boot/$f > "$D/$f.part" < /dev/null
    [ "$(shasum -a 256 < "$D/$f.part" | cut -c1-64)" = "$(tools/alpine.sh ssh $a "sha256sum < /boot/$f" < /dev/null | cut -c1-64)" ] ||
        { echo "alpine-kernel: $f was damaged on the way" >&2; exit 1; }
    mv -f "$D/$f.part" "$D/$f"
done
tools/alpine.sh ssh $a "sed -n 's/^ *APPEND //p' /boot/extlinux.conf" < /dev/null > "$D/cmdline"
grep -q '^root=UUID=' "$D/cmdline"
(cd "$D" && shasum -a 256 root.qcow2 data.img big.bin vmlinuz-virt initramfs-virt cmdline > SHA256SUMS) || exit 1
cat "$D/SHA256SUMS"
