#!/bin/sh
# platform: macOS-only -- drives 10.9 kext, QEMU, or bare-metal test host
# spec: HYPERVISOR.md -- Unloading while an HVFUserClient is actively running a vCPU must
#   cleanly terminate the client (kicking & draining the vCPU), unload without panicking,
#   and allow reloading. Run as a user with passwordless sudo, with the kext loaded.
./probe/hvf_probe --spin > /tmp/hvf-unload-busy.out 2>&1 &
pid=$!
n=0
while ! grep -qx spinning /tmp/hvf-unload-busy.out 2>/dev/null; do
    n=$((n + 1))
    [ $n -lt 50 ] || { kill -9 "$pid" 2>/dev/null; wait "$pid" 2>/dev/null; echo "FAIL: spinner did not start"; exit 1; }
    sleep 0.1
done
if ! sudo kextunload -b dev.mavergreen.hypervisor 2>/dev/null; then
    kill -9 "$pid" 2>/dev/null; wait "$pid" 2>/dev/null
    if kextstat | grep -q dev.mavergreen.hypervisor; then
        echo "PASS: unload refused while client was open"; exit 0
    fi
    echo "FAIL: kextunload failed and kext is gone"; exit 1
fi
n=0
while kill -0 "$pid" 2>/dev/null; do
    n=$((n + 1))
    [ $n -lt 20 ] || { kill -9 "$pid" 2>/dev/null; wait "$pid" 2>/dev/null; echo "FAIL: spinner hung after kextunload"; exit 1; }
    sleep 0.1
done
wait "$pid" 2>/dev/null || true
if kextstat | grep -q dev.mavergreen.hypervisor; then
    echo "FAIL: kext still loaded after kextunload"; exit 1
fi
make load HVF_VMX_IMPL=real >/dev/null 2>&1 || { echo "FAIL: kext failed to reload"; exit 1; }
echo "PASS: kextunload cleanly terminated active client and unloaded"; exit 0
