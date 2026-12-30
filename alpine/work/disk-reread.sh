#!/bin/sh
# platform: host-agnostic
# spec: HYPERVISOR.md -- After a reboot: what disk-write left.
set -eu
a=$(sha256sum /root/w)
echo "RESULT disk-reread ${a%% *}"
