#!/bin/sh
# platform: macOS-only -- drives 10.9 kext, QEMU, or bare-metal test host
# usage: tools/guesttest.sh MAKE-ARGS...   e.g. tools/guesttest.sh test HVF_VMX_IMPL=real
# spec: HYPERVISOR.md -- Copies this tree to ~/hvf on the machine under test (tools/on.sh) and runs
#   make there. With HVF_TARGET=local it only runs make. The dev guest gets the
#   tree as it is; any other machine gets the last commit, and only if nothing
#   that it would run has changed since.
set -eu
cd "$(dirname "$0")/.."
put='sudo rm -rf hvf hvf.new && mkdir hvf.new && tar xf - -C hvf.new 2>/dev/null; mv hvf.new hvf'
case ${HVF_TARGET:-dev} in
local) exec make "$@" ;;
dev) tar cf - --exclude .git --exclude .superpowers --exclude docs --exclude build \
        --exclude '*.kext' --exclude '*.framework' --exclude hvf_probe . | tools/on.sh "$put" ;;
*)  what="Makefile alpine common kext probe shim tests tools"
    [ -z "$(git status --porcelain -- $what)" ] || { echo "guesttest: commit first; $HVF_TARGET gets only commits" >&2; exit 1; }
    git archive HEAD $what | tools/on.sh "$put" ;;
esac
tools/on.sh "cd hvf && make $*"
