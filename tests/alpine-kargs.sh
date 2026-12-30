#!/bin/sh
# platform: macOS-only -- drives 10.9 kext, QEMU, or bare-metal test host
# usage: tests/alpine-kargs.sh   (where tests/alpine-work.sh runs)
# spec: HYPERVISOR.md -- ALPINE_KARGS must reach the kernel, and stay across a reboot, and the image
#   must otherwise boot as it does by itself.
set -u
cd "$(dirname "$0")/.." || exit 1
bad=0 n=0
ok() { n=$((n + 1)); [ "$2" = "$3" ] || { bad=$((bad + 1)); echo "$1: wanted $2, got $3"; }; }
has() { case " $line " in *" $1 "*) echo yes ;; *" $1="*) echo yes ;; *) echo no ;; esac; }
trap 'tools/alpine.sh kill hvf' EXIT
tools/alpine.sh up hvf || exit 1
own=$(tools/alpine.sh ssh hvf cat /proc/cmdline); own=$(echo "$own" | tr ' ' '\n' | grep -v -e '^BOOT_IMAGE=' -e '^initrd=' -e '^tsc_early_khz=' | tr '\n' ' ')
tools/alpine.sh down hvf
ALPINE_KARGS='hvftest=1 -no_timer_check tsc_early_khz=3500055' tools/alpine.sh up hvf || exit 1
for boot in first second; do
    line=$(tools/alpine.sh ssh hvf cat /proc/cmdline)
    ok "$boot boot: the argument is there" yes "$(has hvftest)"
    ok "$boot boot: the one taken out is not" no "$(has no_timer_check)"
    ok "$boot boot: one tsc_early_khz, ours" 1 "$(echo "$line" | tr ' ' '\n' | grep -c '^tsc_early_khz=')"
    for w in $own; do [ $w = no_timer_check ] || ok "$boot boot: $w is kept" yes "$(has "$w")"; done
    [ $boot = second ] || tools/alpine.sh reboot hvf
done
[ $bad -eq 0 ] && echo "KARGS PASS: $n cases" || { echo "KARGS FAIL: $bad of $n"; exit 1; }
