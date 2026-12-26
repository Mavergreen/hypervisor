#!/bin/sh
# usage: tools/guesttest.sh MAKE-ARGS...   e.g. tools/guesttest.sh test HVF_VMX_IMPL=real
# Copies this tree into the hvfdev guest (~/hvf) and runs make there.
# Kexts are built and loaded only in the guest, never on the host.
set -eu
cd "$(dirname "$0")/.."
tar cf - --exclude .git --exclude .superpowers --exclude docs \
    --exclude '*.kext' --exclude '*.framework' --exclude hvf_probe . |
  tools/devvm.sh ssh 'sudo rm -rf hvf hvf.new && mkdir hvf.new && tar xf - -C hvf.new 2>/dev/null; mv hvf.new hvf'
tools/devvm.sh ssh "cd hvf && make $*"
