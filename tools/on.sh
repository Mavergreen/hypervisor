#!/bin/sh
# platform: macOS-only -- drives 10.9 kext, QEMU, or bare-metal test host
# usage: tools/on.sh CMD   Runs CMD in a shell on the machine under test, with
# spec: HYPERVISOR.md -- this command's input, output and exit status. HVF_TARGET says which machine:
#   dev (default)   the hvfdev guest (tools/devvm.sh)
#   local           this one
#   anything else   a host for ssh
#   On all of them this tree is ~/hvf, QEMU is ~/qemu and the Alpine set ~/alpine.
cd "$(dirname "$0")/.." || exit 1
case ${HVF_TARGET:-dev} in
dev) exec tools/devvm.sh ssh "$1" ;;
local) cd && exec sh -c "$1" ;;
*) exec ssh -o BatchMode=yes -o ConnectTimeout=10 -o ServerAliveInterval=15 -o ServerAliveCountMax=4 \
    -o WarnWeakCrypto=no "$HVF_TARGET" "$1" ;;
esac
