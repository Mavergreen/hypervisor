#!/bin/sh
# platform: macOS-only -- drives 10.9 kext, QEMU, or bare-metal test host
# spec: HYPERVISOR.md -- Runs on the machine under test; tools/metal.sh sends it there on stdin, or
#   starts the copy in ~/hvf. usage: sh -s VERB ARGS
#   state            what the runner needs to know, as key=value lines
#   canary           2 GB written beforehand, read from the disk: ok, damaged, none
#   unlocked         may the real kext be loaded here?
#   start RUNG       runs a rung, detached; its output is ~/metal/RUNG.out
#   since RUNG N ID  "SESSION RUNNING", then that output from byte N on
#   warnings RUNG    what the kext logged since the rung began, but for its
#                    load lines and what a test caused on purpose
#   panic NAME       prints that panic report
#   verify           checks the system volume
#   run RUNG         the rung itself: "STEP name" before each step, at the end
#                    "RUNG PASS" or "RUNG FAIL: why"
M=${HOME:?}/metal R=${HOME:?}/metal/live.noindex REPORTS=/Library/Logs/DiagnosticReports
export HVF_TARGET=local
yes_if() { if "$@" > /dev/null 2>&1; then echo yes; else echo no; fi; }
virtual() { sysctl -n machdep.cpu.features | tr ' ' '\n' | grep -qx VMM; }
mkdir -p "$M" "$R"

case ${1:-} in
state)
    echo "session=$(sysctl -n kern.bootsessionuuid)"
    echo "model=$(sysctl -n hw.model)"
    # spec: HYPERVISOR.md -- An automount that nobody has touched is a map, not a volume of type nfs.
    echo "nfs=$(mount | awk '/\(nfs/ { print $3 }' | tr '\n' ' ' | sed 's/ $//')"
    echo "disk0s4=$(yes_if sh -c 'mount | grep -q "^/dev/disk0s4 "')"
    echo "fusion=$(yes_if sh -c 'kextstat | grep -q com.vmware.kext.vmx86')"
    echo "vm=$(yes_if sh -c 'ps -axo comm | grep -v grep | grep -Eq "vmware-vmx|VBoxHeadless|VirtualBoxVM"')"
    echo "qemu=$(yes_if sh -c 'ps -axo comm | grep -v grep | grep -q qemu-system')"
    if pmset -g ps | grep -q "AC Power"; then echo power=AC; else echo power=battery; fi
    ls $REPORTS 2> /dev/null | sed -n 's/^\(.*\.panic\)$/panic=\1/p' ;;
canary)
    [ -s $M/canary ] && [ -s $M/canary.sum ] || { echo none; exit 1; }
    sudo -n purge || exit 1
    if [ "$(shasum -a 256 < $M/canary)" = "$(cat $M/canary.sum)" ]; then echo ok; else echo damaged; exit 1; fi ;;
unlocked) sh $HOME/hvf/tools/unlocked.sh 2>&1 ;;
start)
    r=$2
    set -e
    : > $R/$r.out; : > $M/$r.expected; date +%s > $M/$r.began
    # spec: HYPERVISOR.md -- The detached child records its own PID before publishing the launch ID.
    id=${3:?launch identifier required}
    nohup sh "$HOME/hvf/tools/metal-rung.sh" run "$r" "$id" > /dev/null 2>&1 < /dev/null &
    n=0
    until [ "$(cat "$M/$r.id" 2>/dev/null)" = "$id" ]; do
        n=$((n + 1)); [ "$n" -lt 10 ] || exit 1
        sleep 1
    done ;;
since)
    # spec: HYPERVISOR.md -- Looked at before the output is read: what ended has written everything.
    r=$2 running=no
    boot=$(sysctl -n kern.bootsessionuuid) || exit 1
    if [ "$(cat $M/$r.id 2>/dev/null)" != "${4:?launch identifier required}" ]; then
        echo "$boot stale"; exit 0
    fi
    pid=$(cat $M/$r.pid) || exit 1
    case $pid in ''|*[!0-9]*) echo "$boot pending"; exit 0 ;; esac
    kill -0 "$pid" 2>/dev/null && running=yes
    echo "$boot $running"
    tail -c +$(($3 + 1)) $R/$r.out ;;
warnings)
    began=$(cat "$M/$2.began") || exit 1
    messages=$(sudo -n syslog -F '$((Time)(sec)) $Message' -k Sender kernel -k Message S 'hvf:' -k Time ge "$began") || exit 1
    printf '%s\n' "$messages" |
        awk -v f=$M/$2.expected 'BEGIN { while ((getline l < f) > 0) { split(l, a, " "); n++; from[n] = a[1]; to[n] = a[2] } }
            { t = $1; sub(/^[^ ]* /, "") }
            /hvf: loaded/ || /hvf: unloaded/ || /hvf: HVFService started/ || /hvf: HVFService stopped/ { next }
            /^hvf: VMLAUNCH failed, VM-instruction error 7$/ {
                for (i = 1; i <= n; i++) if (t >= from[i] && t <= to[i]) next
            }
            { print }' ;;
panic) cat "$REPORTS/$(basename "$2")" ;;
verify) v=$(diskutil verifyVolume / 2>&1) && echo ok || { echo "$v" | tail -5; exit 1; } ;;
run) r=$2
    echo $$ > "$M/$r.pid" && echo "${3:?launch identifier required}" > "$M/$r.id" || exit 1 ;;
*) sed -n 2,16p "$0" >&2; exit 2 ;;
esac
rc=$?
[ "$1" = run ] || exit $rc

cd $HOME/hvf || exit 1
. tools/wired.sh
exec > $R/$r.out 2>&1
P="./probe/hvf_probe" K=/tmp/hvf-load/hvf.kext work= loads=
if virtual; then soak=300 long=${METAL_LONG:-20}; else soak=10000 long=${METAL_LONG:-240}; fi

# spec: HYPERVISOR.md -- To the platter: a reset must not take the name of the step with it.
flush() { /usr/bin/python -c 'import fcntl, sys; fcntl.fcntl(open(sys.argv[1], "a"), 51)' $R/$r.out; }
stop() { [ -z "$work$loads" ] || kill $work $loads 2> /dev/null; work= loads=; }
alpine= spinner=
stop_spin() {
    [ -n "$spinner" ] || return 0
    pid=$(head -1 "$R/spin.out")
    case $pid in ''|*[!0-9]*) return 1 ;; esac
    [ "$(ps -p "$pid" -o command=)" = "./probe/hvf_probe --spin" ] || return 1
    sudo -n kill -9 "$pid" || return 1
    wait "$spinner" 2>/dev/null || :
    spinner=
}
fail() {
    trap - INT TERM HUP
    stop
    stop_spin || echo "check whether the spinning probe is still running"
    [ -z "$alpine" ] || sh tools/alpine.sh kill hvf
    unload || echo "the kext is still loaded"
    echo "RUNG FAIL: $*"; flush; exit 1
}
trap 'fail "interrupted"' INT TERM HUP
say() { echo "STEP $*"; flush; }
step() { what=$1; shift; say "$what"; "$@" || fail "$what"; }
loaded() { kextstat | grep -q dev.mavergreen.hypervisor; }
load() { loaded || make load HVF_VMX_IMPL=real > $R/load.out 2>&1 || { tail -5 $R/load.out; return 1; }; }
unload() { ! loaded || { sudo -n kextunload -b dev.mavergreen.hypervisor && ! loaded; }; }
wired() { vm_stat | awk '/Pages wired down/ { sub(/\./, "", $4); print $4 }'; }
probe() { $P "$@" > $R/probe.out 2>&1; rc=$?; grep -v '^PASS' $R/probe.out | grep .; return $rc; }
# spec: HYPERVISOR.md -- Another process's floating point, beside everything the rung does.
sums() { awk 'BEGIN { for (i = 1; i < 200000; i++) { s += sin(i) * sqrt(i); t = t * 0.999 + s / i } printf "%.17g %.17g\n", s, t }'; }
beside() {
    ref=$(sums)
    while :; do if [ "$(sums)" = "$ref" ]; then echo right; else echo wrong; fi; sleep 2; done >> $R/$r.sums
}
busy() { i=0; while [ $i -lt $(sysctl -n hw.logicalcpu) ]; do yes > /dev/null & loads="$loads $!"; i=$((i + 1)); done; }
# spec: HYPERVISOR.md -- Sleeps for about a minute; the clock wakes it. A wake by the clock may be a
#   dark one, which would go back to sleep: caffeinate stops that.
nap() {
    say "sleep $1"
    began=$(date +%s); n=0
    sudo -n pmset relative wake 60 && sudo -n pmset sleepnow || fail "pmset"
    # spec: HYPERVISOR.md -- It reads 0 on the way to sleep, so a change alone is not a waking.
    until [ "$(sysctl -n kern.waketime | sed 's/.*{ sec = \([0-9]*\),.*/\1/')" -gt $began ]; do
        sleep 2; n=$((n + 1)); [ $n -lt 90 ] || fail "it did not sleep and wake"
    done
    caffeinate -u -t 120 &
    echo "slept:$(sysctl -n kern.sleeptime | sed 's/.*}//'), woke:$(sysctl -n kern.waketime | sed 's/.*}//')"
    sleep 5
}
alpine_pass() { sh tests/alpine-work.sh hvf; }
wake_read() {
    expected=$(awk '$1 == "disk-read" { print $2 }' alpine/reference)
    actual=$(sh tools/alpine.sh ssh hvf /work/disk-read) || return 1
    echo "$actual"
    [ -n "$expected" ] && [ "$actual" = "RESULT disk-read $expected" ]
}

# spec: HYPERVISOR.md -- Kernel arguments for Alpine on this machine, if it needs its own.
[ ! -e $M/kargs ] || export ALPINE_KARGS="$(cat $M/kargs)"
: > $R/activity
echo "rung $r on $(sysctl -n hw.model), $(sysctl -n machdep.cpu.brand_string), $(date)"
say "before"
unload || fail "a kext from before does not unload"
# spec: HYPERVISOR.md -- The first sleep since a boot leaves the system itself holding more memory.
[ "$r" != 7c ] || { echo "wired pages before any sleep of ours: $(wired)"; nap "with no kext"; sleep 20; }
wired_settle || fail "wired pages never settled"
w0=$(wired); : > $R/$r.sums; beside & work=$!

case $r in
1)
    step "first load" load
    step "first unload" unload
    i=1; while [ $i -le 50 ]; do
        say "load and unload $i"
        sudo -n kextload $K && loaded || fail "load $i"
        unload || fail "unload $i"
        i=$((i + 1))
    done
    step "load" load
    step "raw capabilities" $P --rawcaps
    step "a new VMCS, never entered" $P --fresh-dump ;;
2)
    step "load" load
    for t in skeleton prot32 regs long fpu irq kick mem count smp multivm wiredcap; do step "probe $t" probe --only $t; done
    step "wired_bytes zero" sh -c '[ "$(sysctl -n kern.hvf.wired_bytes)" = 0 ]' ;;
3a)
    step "load" load
    for t in star dr; do step "the guest stores a doubtful $t" $P --risky $t-guest; done ;;
3b)
    step "load" load
    for t in star dr; do
        if grep -q "^$t-guest: .*: accepted" $R/3a.out; then step "the kext loads a doubtful $t" $P --risky $t-kext
        elif grep -q "^$t-guest: .*: faulted" $R/3a.out; then say "skipped: no guest can store a doubtful $t here"
        else fail "3a.out does not say what became of $t"; fi
    done ;;
4)
    step "load" load
    step "the probe 100 times" probe 100
    step "the probe $soak times" sh tests/fpu-soak.sh $soak
    busy
    step "the probe $soak times, every CPU busy" sh tests/fpu-soak.sh $soak
    kill $loads; loads= ;;
5)
    step "the suite" env HVF_FLOOD_WINDOW="$M/$r.expected" sh tools/suite.sh
    step "load" load
    step "a client killed in the guest" sh tests/kill-running.sh ;;
6a)
    step "the firmware's banner" sh tests/qemu-banner.sh
    step "Linux, 20 times" sh tests/qemu-linux.sh 20
    step "QEMU killed during a boot" sh tests/qemu-kill.sh ;;
6b)
    for i in 1 2 3 4 5; do step "Alpine's workloads, pass $i" alpine_pass; done
    step "Alpine's installer" env ALPINE_DIR=$HOME/alpine sh tests/alpine-install.sh hvf
    step "QEMU killed during a disk write" sh tests/alpine-kill.sh ;;
6c)
    step "endurance, $long minutes" sh tests/endurance.sh start $long
    while kill -0 $(cat $HOME/endurance.noindex/running 2> /dev/null) 2> /dev/null; do
        sleep 60; echo "$(date +%T) $(wc -l < $HOME/endurance.noindex/results.log 2> /dev/null | tr -d ' ') results"
    done
    say "the report"
    if ! sh tests/endurance.sh report > $R/report 2>&1; then
        cat $R/report
        [ "$(grep '^FAIL' $R/report | cut -d: -f2)" = " zones" ] || fail "the report"
        # spec: HYPERVISOR.md -- Zones alone: is it the kext? Counted, not guessed.
        step "allocations inside the kext" sh tests/ioctl-alloc.sh
    else cat $R/report; fi ;;
7a|7b)
    step "load" load
    step "the probe 100 times" probe 100
    step "Alpine's workloads" alpine_pass
    step "load again" load
    step "the probe after it" probe ;;
7c)
    step "load" load
    step "the probe before" probe
    nap "with no VM"
    step "the probe after waking 100 times" probe 100
    step "Alpine's workloads after waking" alpine_pass
    step "unload after waking" unload
    step "load after waking" load
    say "Alpine up"
    rc=0; sh tools/alpine.sh up hvf || rc=$?
    [ "$rc" -eq 3 ] || alpine=1
    [ "$rc" -eq 0 ] || fail "Alpine up"
    nap "with an idle Alpine"
    step "Alpine answers after waking" sh tools/alpine.sh ssh hvf 'cat /proc/uptime; dmesg | tail -3'
    step "verify disk read after waking" wake_read
    step "Alpine down" sh tools/alpine.sh down hvf
    alpine=
    say "a spinning vcpu"
    sudo -n sh -c 'echo $$; exec ./probe/hvf_probe --spin' > "$R/spin.out" 2>&1 &
    spinner=$!
    sleep 2
    grep -qx spinning "$R/spin.out" || fail "the probe did not start spinning"
    nap "with a spinning vcpu"
    a=$(sysctl -n kern.hvf.entries); sleep 2; b=$(sysctl -n kern.hvf.entries)
    echo "entries $a, 2 s later $b"
    stop_spin || fail "stop the spinning probe"
    sleep 1
    [ "$b" -gt "$a" ] || fail "the vcpu that spun through sleep"
    step "the probe after that" probe ;;
*) fail "no rung $r" ;;
esac

step "unload" unload
stop
say "after"
right=$(grep -c right $R/$r.sums) wrong=$(grep -c wrong $R/$r.sums)
echo "$right floating-point results beside it right, $wrong wrong"
[ $wrong -eq 0 ] && [ $right -ge 1 ] || fail "another process's floating point"
wired_settle || fail "wired pages never settled"
w1=$(wired); echo "wired pages: $w0 before, $w1 after"
# spec: HYPERVISOR.md -- The tests inside have tighter limits. This is for what they cannot see.
[ $((w1 - w0)) -le ${METAL_WIRED:-2000} ] || fail "wired pages went from $w0 to $w1"
echo "RUNG PASS"
flush
