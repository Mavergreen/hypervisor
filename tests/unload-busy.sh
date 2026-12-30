#!/bin/sh
# platform: macOS-only -- drives 10.9 kext, QEMU, or bare-metal test host
# spec: HYPERVISOR.md -- The kext must refuse to unload while /dev/hvf is open: unloading frees the
#   lock and the code an ioctl in progress is using. Run in the guest, as a user
#   with passwordless sudo, with the kext loaded.
sudo sh -c 'exec 3<>/dev/hvf; sleep 4' &
sleep 1
if sudo kextunload -b com.schmonz.hvf 2>/dev/null; then
    echo "FAIL: kext unloaded while /dev/hvf was open"; wait; exit 1
fi
wait
if kextstat | grep -q com.schmonz.hvf; then
    echo "PASS: unload refused while /dev/hvf was open"; exit 0
fi
echo "FAIL: kext is gone"; exit 1
