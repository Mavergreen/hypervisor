#!/bin/sh
# platform: macOS-only -- drives 10.9 kext, QEMU, or bare-metal test host
# usage: tests/endurance-run.sh MINUTES   (in the dev guest, from the tree's
# spec: HYPERVISOR.md -- top, kext built; tests/endurance.sh starts it)
#   Loads an Alpine guest under hvf for MINUTES and logs what
#   tests/endurance.sh report judges to ~/endurance.noindex. BASELINE is how many idle
#   minutes come first (default 10).
export HVF_TARGET=local
L=$HOME/endurance.noindex A=tools/alpine.sh
minutes=$1
ntp=/System/Library/LaunchDaemons/org.ntp.ntpd.plist
say() { echo "$(date +%T) $*"; }
wired() { vm_stat | awk '/Pages wired down/ { sub(/\./, "", $4); print $4 }'; }
memory() {
    wired > "$L/wired.$1"
    sudo -n zprint > "$L/$1.zprint"
    netstat -m > "$L/$1.network"
    sysctl kstat.spl.misc.spl_misc.os_mem_alloc kstat.zfs.misc.arcstats.size > "$L/$1.zfs" 2>/dev/null || :
}
echo $$ > $L/running
echo $minutes > $L/minutes
www=
finish() {
    [ -z "$www" ] || kill $www
    sudo launchctl load $ntp
    rm -f $L/running
}
trap finish EXIT
trap 'echo 1 > $L/ended; $A kill hvf; exit 1' INT TERM
began=$(date +%s)
sudo launchctl unload $ntp
# spec: HYPERVISOR.md -- Loaded afresh, so that the counters and the log are this run's alone.
sudo kextunload -b dev.mavergreen.hypervisor 2> /dev/null
make load HVF_VMX_IMPL=real > /dev/null 2>&1 || { echo 1 > $L/ended; echo "the kext does not load"; exit 1; }

# spec: HYPERVISOR.md -- sample N: the counters, zones and clocks now. Alpine's clock is read between
#   two readings of this system's clocks, over a connection that is already up.
#   It is /proc/uptime: busybox date has no fractions of a second, and nothing
#   in the image sets the wall clock, so the two run together.
sample() {
    sudo zprint | awk '/^kalloc\.|^vm\.pages/ { print $1, $7 }' > $L/sample-$1.zones
    sysctl kern.hvf > $L/sample-$1.hvf
    wired > $L/sample-$1.wired
    /usr/bin/python - $1 > $L/sample-$1.clock 2>> $L/run.log <<'END'
import ctypes, subprocess, sys, time
c = ctypes.CDLL("/usr/lib/libSystem.dylib")
c.mach_absolute_time.restype = ctypes.c_uint64
base = (ctypes.c_uint32 * 2)()
c.mach_timebase_info(base)
def now():
    return time.time(), c.mach_absolute_time() * base[0] / base[1] / 1e9
guest = "-"
if sys.argv[1] == "0":
    a = b = now()
else:
    p = subprocess.Popen(["sh", "tools/alpine.sh", "ssh", "hvf", "echo ready; read x; read -r up idle < /proc/uptime; echo $up"],
                         stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    p.stdout.readline()
    a = now(); p.stdin.write("\n"); p.stdin.flush()
    guest = p.stdout.readline().strip()
    b = now()
print "%s %.6f %.6f %.6f %.6f" % (guest, a[0], b[0], a[1], b[1])
END
    say "sample $1: $(cat $L/sample-$1.clock)"
}

say "idle for ${BASELINE:-10} minutes"
sleep $((${BASELINE:-10} * 60))
sample 0
memory before
$A up hvf || { [ $? -eq 3 ] || $A kill hvf; echo 1 > $L/ended; exit 1; }
port=$L/port
(cd $HOME/alpine && exec /usr/bin/python $HOME/hvf/tools/www.py $port) > $L/www.log 2>&1 & www=$!
until [ -s $port ]; do sleep 1; done
end=$(($(date +%s) + minutes * 60))

# spec: HYPERVISOR.md -- work NAME [ARG]: one iteration; "time name status last-line" to the log.
work() {
    [ ! -d $HOME/metal/live.noindex ] || echo "$(date +%T) start $1" >> $HOME/metal/live.noindex/activity
    t0=$(date +%s)
    out=$(perl tools/timed.pl 3600 $A ssh hvf "/work/$*" < /dev/null 2>&1); rc=$?
    echo "$(date +%s) $1 $rc $(echo "$out" | tail -1)" >> $L/results.log
    [ ! -d $HOME/metal/live.noindex ] || echo "$(date +%T) end $1 $(($(date +%s) - t0)) status $rc" >> $HOME/metal/live.noindex/activity
}
(while [ $(date +%s) -lt $end ]; do work compile; done) & one=$!
(while [ $(date +%s) -lt $end ]; do work net-out $(cat $port); work disk-write; done) & two=$!
(while [ $(date +%s) -lt $end ]; do
    t=$(date +%s)
    if perl tools/timed.pl 50 $A ssh hvf true < /dev/null > /dev/null 2>&1; then r=ok; else r=fail; fi
    echo "$t $r $(($(date +%s) - t))" >> $L/probe.log
    s=$((t + 60 - $(date +%s))); [ $s -le 0 ] || sleep $s
done) & three=$!
# spec: HYPERVISOR.md -- Apart from the probes, so that a guest that hangs cannot hold one up.
(while [ $(($(date +%s) + 300)) -lt $end ]; do
    sleep 300; perl tools/timed.pl 50 $A ssh hvf dmesg < /dev/null >> $L/alpine.log
done) & four=$!

# spec: HYPERVISOR.md -- Hourly, or four times in a shorter run; the first a minute in, the last at the end.
sleep 60; sample 1
step=$((minutes * 15)); [ $step -le 3600 ] || step=3600
i=1
while [ $(($(date +%s) + step)) -le $((end + 60)) ]; do
    i=$((i + 1)); t=$((end - minutes * 60 + (i - 1) * step - $(date +%s)))
    [ $t -le 0 ] || sleep $t
    sample $i
done
say "the time is up"
wait $one $two $three $four
perl tools/timed.pl 50 $A ssh hvf dmesg < /dev/null >> $L/alpine.log
rc=0; $A down hvf || rc=1
sleep 30
memory after
# spec: HYPERVISOR.md -- From the system's log, since dmesg keeps only the last 16 KB. No load line
#   means that the log does not reach back to the start.
sudo syslog -k Sender kernel -k Message S 'hvf:' -k Time ge $began |
    awk '/hvf: (loaded|HVFService started)/ { s = ""; seen = 1; next } /hvf:/ && !/(unloaded|HVFService started|HVFService stopped)/ { s = s $0 "\n" }
        END { if (!seen) print "hvf: no load line in the log"; printf "%s", s }' > $L/hvf.log
cp /private/var/tmp/hvf-alpine-run/console $L/console
say "ended, status $rc"
echo $rc > $L/ended
