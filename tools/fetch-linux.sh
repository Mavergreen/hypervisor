#!/bin/sh
# platform: macOS-only -- drives 10.9 kext, QEMU, or bare-metal test host
# usage: tools/fetch-linux.sh   (on the host)
# spec: HYPERVISOR.md -- Fetches the Linux kernel and initramfs that tests/qemu-linux.sh boots, from
#   one Alpine release, checks them against the hashes below, and copies them to
#   ~/qemu in the dev guest. The hashes were taken from these files after
#   alpine-netboot-3.25.1-x86_64.tar.gz, which holds the same two files, matched
#   Alpine's published SHA-256 (d5bb8a55...ecf0316221), 2026-12-26.
set -eu
cd "$(dirname "$0")/.."
DIR=${DIR:-$HOME/vm-scratch/hvf-linux}
URL=https://dl-cdn.alpinelinux.org/alpine/v3.25/releases/x86_64/netboot-3.25.1
mkdir -p "$DIR"
while read -r sum f; do
    if ! echo "$sum  $DIR/$f" | shasum -a 256 -c >/dev/null 2>&1; then
        curl -fsSL -o "$DIR/$f.part" "$URL/$f"
        echo "$sum  $DIR/$f.part" | shasum -a 256 -c >/dev/null || { echo "$f: wrong hash" >&2; exit 1; }
        mv "$DIR/$f.part" "$DIR/$f"
    fi
done <<SUMS
e0d2b6564c86a6979191387635e362b980ae948046dc0e4c85112064245adea2 vmlinuz-virt
229a8c43670fb2bebcfa8d8970cd91db64475b96ac00e7b949f6b681ff61c878 initramfs-virt
SUMS
tar cf - -C "$DIR" vmlinuz-virt initramfs-virt | tools/on.sh 'mkdir -p qemu && tar xf - -C qemu'
echo "kernel and initramfs are in the guest's ~/qemu"
