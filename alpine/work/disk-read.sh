#!/bin/sh
# platform: host-agnostic
# spec: HYPERVISOR.md -- Every byte of a large file and of the whole read-only data disk.
set -eu
echo 3 > /proc/sys/vm/drop_caches
a=$(sha256sum /work/big.bin)
b=$(sha256sum /dev/vdb)
echo "RESULT disk-read ${a%% *},${b%% *}"
