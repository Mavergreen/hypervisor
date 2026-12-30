# platform: macOS-only -- drives 10.9 kext, QEMU, or bare-metal test host
# spec: HYPERVISOR.md -- Sourced. wired_check BEFORE AFTER LIMIT TRY: judges one reading of wired
#   pages around something that must leave none behind. Returns 0 if they agree
#   within LIMIT; 1 to measure again: a small miss, which the kernel's own
#   one-off growth can cause; 2 to fail: a third miss, or one of 1000 pages or
#   more, which is not small change even if it happens once.
wired_check() {
    [ -n "$1" ] && [ -n "$2" ] || { echo "no reading of wired pages"; return 2; }
    wired_d=$(($2 - $1)); [ $wired_d -ge 0 ] || wired_d=$((-wired_d))
    [ $wired_d -gt $3 ] || return 0
    echo "wired pages went from $1 to $2, try $4"
    [ $wired_d -lt 1000 ] && [ $4 -lt 3 ] && return 1
    return 2
}
# spec: HYPERVISOR.md -- Waits until wired pages hold still on the machine under test: in the first
#   minute after a start the system itself wires thousands more.
wired_settle() {
    tools/on.sh 'w() { vm_stat | awk "/Pages wired down/ { sub(/\\./, \"\", \$4); print \$4 }"; }
        a=$(w); n=0; while [ $n -lt 18 ]; do sleep 5; b=$(w); d=$((b - a)); a=$b; n=$((n + 1))
            [ $d -le 20 ] && [ $d -ge -20 ] && exit 0; done
        echo "wired pages never settled"; exit 1'
}
