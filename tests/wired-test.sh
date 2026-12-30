#!/bin/sh
# platform: macOS-only -- drives 10.9 kext, QEMU, or bare-metal test host
# usage: tests/wired-test.sh
# spec: HYPERVISOR.md -- The rule in tools/wired.sh, on made-up page counts.
cd "$(dirname "$0")/.." || exit 1
. tools/wired.sh
n=0 bad=0
expect() {      # wanted status, then wired_check's arguments
    n=$((n + 1)); want=$1; shift
    rc=0; wired_check "$@" > /dev/null || rc=$?
    [ $rc -eq $want ] || { bad=$((bad + 1)); echo "wired_check $*: wanted $want, got $rc"; }
}
expect 0 70000 70100 100 1      # within the limit
expect 1 70000 70110 100 1      # a small miss: look again
expect 1 70000 70110 100 2
expect 2 70000 70110 100 3      # three in a row
expect 2 70000 201000 200 1     # a guest's whole memory, once
expect 2 70000 71001 200 1
expect 1 70110 70000 100 1      # unwired too much
expect 2 71500 70000 100 1
expect 2 70000 "" 100 1         # no reading
[ $bad -eq 0 ] && echo "WIRED TEST PASS: $n cases" || { echo "WIRED TEST FAIL: $bad of $n"; exit 1; }
