#!/bin/sh
# platform: host-agnostic
# spec: HYPERVISOR.md -- Writes 128 MiB of known content and reads it back from the disk, not from
#   memory. Leaves the file for disk-reread, after a reboot.
set -eu
rm -f /root/w
head -c 134217728 /dev/zero |
    openssl enc -aes-128-ctr -K 00000000000000000000000000000003 -iv 00000000000000000000000000000000 > /root/w
sync
echo 3 > /proc/sys/vm/drop_caches
a=$(sha256sum /root/w)
echo "RESULT disk-write ${a%% *}"
