#!/bin/sh
# platform: host-agnostic
# usage: tests/endurance-report-test.sh
# spec: HYPERVISOR.md -- tests/endurance.sh report on made-up logs: a good run passes, and each
#   planted fault fails exactly its own condition.
cd "$(dirname "$0")/.." || exit 1
W=$(mktemp -d /tmp/endurance-test.XXXXXX); trap 'rm -r "$W"' EXIT
n=0 bad=0
good() {        # a four-hour run without a fault, in $W/d
    [ ! -d "$W/d" ] || rm -r "$W/d"
    mkdir "$W/d"
    (cd "$W/d" || exit
    echo 240 > minutes; echo 0 > ended
    printf 'compile aa\nnet-out bb\ndisk-write cc\n' > reference
    for i in 1 2 3; do printf '%s compile 0 RESULT compile aa\n%s net-out 0 RESULT net-out bb\n%s disk-write 0 RESULT disk-write cc\n' $i $i $i; done > results.log
    awk 'BEGIN { for (i = 0; i < 239; i++) print i * 60, (i == 1 ? "fail" : "ok"), 1 }' > probe.log
    printf 'hvftest login: \n' > console
    printf '[ 1.0] clocksource: Watchdog hpet read timed out. Readout sequence took: 1ns\n' > alpine.log
    : > hvf.log
    echo 65000 > wired.before; echo 65100 > wired.after
    for i in 0 1 2 3 4 5; do
        # spec: HYPERVISOR.md -- guest time, then the dev guest's wall and mach clocks before and after
        echo "$((1000 + i * 3600)).5 $((1000 + i * 3600)).1 $((1000 + i * 3600)).3 $((50 + i * 3600)).1 $((50 + i * 3600)).3" > sample-$i.clock
        printf 'kalloc.16 %s\nkalloc.64 100\nvm.pages %s\n' $((500 + i % 2)) $((900 + i % 2)) > sample-$i.zones
        printf 'kern.hvf.entries: %s\nkern.hvf.irqoff_hist: %s 10 1 0\n' $((i * 100000)) $((i * 100000 - 11)) > sample-$i.hvf
    done)
}
expect() {      # what is wrong, the failing condition ("" for none)
    n=$((n + 1)); out=$(sh tests/endurance.sh report "$W/d" 2>&1); rc=$?
    f=$(echo "$out" | sed -n 's/^FAIL: \([a-z-]*\).*/\1/p' | tr '\n' ' '); f=${f% }
    last=$(echo "$out" | tail -1)
    if [ -z "$2" ]; then w='ENDURANCE PASS' s=0; else w='ENDURANCE FAIL' s=1; fi
    [ "$f" = "$2" ] && [ "$last" = "$w" ] && [ $rc -eq $s ] ||
        { bad=$((bad + 1)); echo "$1: wanted '$2' and '$w', got '$f' and '$last', status $rc"; }
}
good; expect "a good run" ""
good; echo '9 compile 0 RESULT compile ab' >> "$W/d/results.log"; expect "a wrong result" results
good; echo '9 net-out 1 RESULT net-out bb' >> "$W/d/results.log"; expect "a failed command" results
good; echo '9 net-out 142 ' >> "$W/d/results.log"; expect "a hung command" results
sedi() { sed "$1" "$2" > "$2.new" && mv "$2.new" "$2"; }
good; sedi '/compile/d' "$W/d/results.log"; expect "no compile finished" compile
good; echo 'hvf: host CR0 was 1' > "$W/d/hvf.log"; expect "a kext warning" kext-log
for l in 'watchdog: BUG: soft lockup - CPU#0 stuck' 'rcu: INFO: rcu_preempt self-detected stall on CPU' \
    'clocksource: timekeeping watchdog: Marking clocksource tsc-early as unstable because' \
    'tsc: Marking TSC unstable due to clocksource watchdog' 'INFO: task sh:1 blocked for more than 120 seconds' \
    'hung_task: blocked tasks' 'I/O error, dev vda, sector 1' 'BUG: kernel NULL pointer' 'Call Trace:'; do
    good; echo "[ 9.0] $l" >> "$W/d/alpine.log"; expect "$l" guest-log
done
good; echo "14405.1 19000.1 19000.3 18050.1 18050.3" > "$W/d/sample-5.clock"; expect "a slow guest clock" clock
good; echo "19006.5 19000.1 19000.3 18045.1 18045.3" > "$W/d/sample-5.clock"; expect "a stepped dev guest clock" clock
good; for i in 1 2 3 4 5; do sedi 's/\.5 /. /' "$W/d/sample-$i.clock"; done; expect "a guest clock in whole seconds" clock
good; for i in 1 2 3 4 5; do printf 'kalloc.16 500\nkalloc.64 %s\nvm.pages 900\n' $((100 + i)) > "$W/d/sample-$i.zones"; done; expect "a leaking zone" zones
good; for i in 1 2 3 4 5; do printf 'kalloc.16 500\nvm.pages %s\n' $((900 + i)) > "$W/d/sample-$i.zones"; done; expect "vm.pages growing" zones
good; echo 65201 > "$W/d/wired.after"; expect "wired memory left" wired
# spec: HYPERVISOR.md -- An increase accounted for numerically by page tables still fails.
echo 'page_tables 4096 4000K 10000K 1000 2500 1000' > "$W/d/before.zprint"
echo 'page_tables 4096 4804K 10000K 1201 2500 1201' > "$W/d/after.zprint"
expect "page tables also grew" wired
echo "$out" | grep -q '^INFO: page_tables: 1000 to 1201 pages (+201)' ||
    { echo "no page-table measurement"; bad=$((bad + 1)); }
echo 'page_tables 4096 truncated' > "$W/d/after.zprint"
expect "truncated optional snapshot" wired
if echo "$out" | grep -q '^INFO: page_tables:'; then
    echo "reported a truncated reading"; bad=$((bad + 1))
fi
good; echo 64000 > "$W/d/wired.after"; expect "less wired than before" ""
good; printf '14340 fail\n14400 fail\n' >> "$W/d/probe.log"; expect "two probes failed in a row" probe
good; sedi '100,101d' "$W/d/probe.log"; expect "three minutes without a probe" probe
good; sedi '100,$d' "$W/d/probe.log"; expect "probes that stopped early" probe
good; : > "$W/d/sample-3.clock"; expect "a clock sample that failed" clock
good; echo " 10800.1 10800.3 10850.1 10850.3" > "$W/d/sample-3.clock"; expect "a clock sample without the guest's" clock
good; rm "$W"/d/sample-[45].*; expect "samples that stopped early" clock
good; echo "19000.5 18999.1 19002.3 18049.1 18052.3" > "$W/d/sample-5.clock"; expect "a clock read too slowly to judge" clock
good; echo 'Kernel panic - not syncing: Fatal exception' >> "$W/d/console"; expect "a panic on the console" guest-log
good; rm "$W/d/console"; expect "no console" guest-log
good; printf 'kern.hvf.entries: 500000\nkern.hvf.irqoff_hist: 499000 400 500 100\n' > "$W/d/sample-5.hvf"; expect "long interrupts-off windows" irqoff
good; rm "$W/d/ended"; expect "a run that did not end" ended
good; rm "$W"/d/*; expect "an empty directory" "ended results compile kext-log guest-log clock zones wired probe irqoff"
[ $bad -eq 0 ] && echo "REPORT TEST PASS: $n cases" || { echo "REPORT TEST FAIL: $bad of $n"; exit 1; }
