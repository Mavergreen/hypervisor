#!/bin/sh
# platform: host-agnostic
# usage: net-out PORT   Fetches big.bin from a web server on the system QEMU
# spec: HYPERVISOR.md -- runs on.
set -eu
rm -f /root/n
wget -q -O /root/n "http://10.0.2.2:$1/big.bin"
a=$(sha256sum /root/n)
rm -f /root/n
echo "RESULT net-out ${a%% *}"
