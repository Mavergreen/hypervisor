#!/bin/sh
# platform: macOS-only -- drives 10.9 kext, QEMU, or bare-metal test host
# usage: tests/qemu-linux.sh [N] [ACCEL]   (on the host; default 1 hvf)
# spec: HYPERVISOR.md -- Boots Linux in QEMU in the dev guest N times, each time to a shell on the
#   serial console that must answer two commands. Stops at the first failure.
#   LIMIT is the time allowed for one boot, in seconds. EXTRA is added to the
#   kernel's command line, QEMUARGS to QEMU's.
set -eu
cd "$(dirname "$0")/.."
n=${1:-1} accel=${2:-hvf}
cpu=host; [ "$accel" = hvf ] || cpu=max
i=1
while [ "$i" -le "$n" ]; do
    out=$(AFTER='/ #|~ #' SEND='busybox uname -a; echo HVF-SHELL-$((6*7))' UNTIL='HVF-SHELL-42' \
        tools/qemu-guest.sh run "${LIMIT:-600}" -accel "$accel" -machine pc -cpu $cpu -m 256 -smp 1 \
        -display none -monitor none -serial stdio -no-reboot ${QEMUARGS:-} \
        -kernel vmlinuz-virt -initrd initramfs-virt \
        -append "console=ttyS0 rdinit=/bin/sh ${EXTRA:-}" 2>&1 | tr -d '\r') || true
    if echo "$out" | grep -q '^HVF-SHELL-42' && echo "$out" | grep -q '^Linux '; then
        echo "PASS: boot $i of $n, $(echo "$out" | sed -n 's/^qemu-guest: //p') [$accel]: $(echo "$out" | grep -m1 '^Linux ' | cut -c1-60)"
    else
        echo "$out" | tail -40
        echo "FAIL: boot $i of $n [$accel]"
        exit 1
    fi
    i=$((i + 1))
done
