#!/bin/sh
# platform: macOS-only -- drives 10.9 kext, QEMU, or bare-metal test host
# usage: tests/qemu-banner.sh [ACCEL]   (on the host; ACCEL is hvf or tcg, default hvf)
# spec: HYPERVISOR.md -- QEMU in the dev guest must get the firmware to print its banner. SeaBIOS
#   writes its messages to the debug port 0x402, not to the serial port.
set -eu
cd "$(dirname "$0")/.."
accel=${1:-hvf}
out=$(UNTIL='Booting from|No bootable device' tools/qemu-guest.sh run 120 -accel "$accel" -machine pc -m 64 -smp 1 \
      -display none -serial none -monitor none \
      -chardev stdio,id=dbg -device isa-debugcon,iobase=0x402,chardev=dbg \
      -bios bios-256k.bin 2>&1) || true
if echo "$out" | grep -q 'SeaBIOS (version'; then
    echo "PASS: $(echo "$out" | grep -m1 'SeaBIOS (version') [$accel]"
    exit 0
fi
echo "$out" | tail -20
echo "FAIL: no SeaBIOS banner [$accel]"
exit 1
