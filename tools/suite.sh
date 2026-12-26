#!/bin/sh
# usage: tools/suite.sh   (on the host)
# "Run the suite": real-kext probe in the dev guest, the unload test, and a
# check that the kext logged nothing but its load and unload lines.
set -eu
cd "$(dirname "$0")/.."
out=$(tools/guesttest.sh test HVF_VMX_IMPL=real 2>&1) || true
echo "$out" | grep -E '^FAIL|FAILURE' || true
echo "$out" | tail -1 | grep -q '^ALL PASS' || { echo "suite: probe failed"; exit 1; }
tools/devvm.sh ssh 'cd ~/hvf && sh tests/unload-busy.sh' 2>/dev/null | grep -q '^PASS' || { echo "suite: unload-busy failed"; exit 1; }
warn=$(tools/devvm.sh ssh "sudo dmesg | grep 'hvf:' | grep -v loaded" 2>/dev/null || true)
[ -z "$warn" ] || { echo "suite: kext warnings:"; echo "$warn"; exit 1; }
echo "SUITE PASS"
