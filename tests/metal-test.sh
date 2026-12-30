#!/bin/sh
# platform: host-agnostic
# usage: tests/metal-test.sh   (anywhere; needs git, touches no other machine)
# spec: HYPERVISOR.md -- tools/metal.sh against a made-up target: does it refuse, judge and record
#   as it should? Runs in a scratch repository whose tools/on.sh is a stand-in
#   that answers from files in $T.
set -u
cd "$(dirname "$0")/.." || exit 1
D=$(mktemp -d /tmp/hvf-metal-test.XXXXXX) || exit 1
trap 'rm -rf "$D"' EXIT
T=$D/target G=$D/repo L=$D/repo/build/metal/box/log
export T METAL_POLL=0 METAL_LOST=1 METAL_WAIT=6
mkdir -p $G/tools $G/kext $G/shim $G/common $G/probe $G/tests
cp tools/metal.sh tools/metal-rung.sh $G/tools/ 2>/dev/null
echo build/ > $G/.gitignore
echo one > $G/kext/a; echo one > $G/probe/a; echo one > $G/shim/a; echo one > $G/common/a; echo one > $G/tests/a
printf '#!/bin/sh\necho synced >> $T/did\n' > $G/tools/guesttest.sh
cat > $G/tools/on.sh <<'F'
#!/bin/sh
cat > /dev/null
set -- ${1#sh -s }
case $1 in
state) [ ! -e $T/offline ] || exit 255; echo "session=$(cat $T/session)"; cat $T/state ;;
canary|unlocked|warnings|verify) cat $T/$1; exit $(cat $T/$1.rc 2>/dev/null || echo 0) ;;
start) [ ! -e $T/stale ] || exit 255; echo "${3:-old}" > $T/id; echo "start $2" >> $T/did; cp $T/script $T/out; [ ! -e $T/session.next ] || mv $T/session.next $T/session
    [ ! -e $T/canary.rc.next ] || mv $T/canary.rc.next $T/canary.rc
    [ ! -e $T/canary.next ] || mv $T/canary.next $T/canary
    [ ! -e $T/state.next ] || mv $T/state.next $T/state
    [ ! -e $T/offline.next ] || mv $T/offline.next $T/offline
    [ ! -e $T/noack ] || exit 255 ;;
since) n=$(cat $T/gone 2>/dev/null || echo 0)
    if [ $n -gt 0 ]; then echo $((n - 1)) > $T/gone; sleep 1; exit 255; fi
    [ ! -e $T/session.back ] || mv $T/session.back $T/session
    if [ -n "${4:-}" ] && [ "$(cat $T/id)" != "$4" ]; then echo "$(cat $T/session) stale"; exit 0; fi
    echo "$(cat $T/session) $(cat $T/running)"; tail -c +$(($3 + 1)) $T/out ;;
panic) echo "text of $2" ;;
*) echo "the stand-in knows no $1" >&2; exit 9 ;;
esac
F
chmod +x $G/tools/*
(cd $G && git init -q && git add -A && git -c user.name=t -c user.email=t commit -qm one) || exit 1
save() { (cd $G && git add -A && git -c user.name=t -c user.email=t commit -qm more); }

bad=0 n=0
reset_target() {
    rm -rf $T; mkdir $T; echo AAA > $T/session; echo no > $T/running
    printf 'nfs=\ndisk0s4=no\nfusion=no\nvm=no\nqemu=no\npower=AC\npanic=old.panic\n' > $T/state
    echo ok > $T/canary; : > $T/unlocked; : > $T/warnings; echo ok > $T/verify
    printf 'STEP one\nfine\nRUNG PASS\n' > $T/script
}
fresh() { reset_target; rm -rf $G/build; }
set_state() { sed "s|^$1=.*|$1=$2|" $T/state > $T/s; mv $T/s $T/state; }
m() { (cd $G && sh tools/metal.sh box "$@") > $D/say 2>&1; rc=$?; }
# spec: HYPERVISOR.md -- passed RUNG...: a log in which these passed with the source as it is
passed() { for r in "$@"; do reset_target; m climb $r; [ $rc -eq 0 ] || { echo "setup: rung $r: $(cat $D/say)"; bad=$((bad + 1)); }; done; reset_target; }
# spec: HYPERVISOR.md -- want NAME STATUS TEXT EVENT: exit status, a line of what it says, the log's last event
want() {
    n=$((n + 1)); e=$(awk 'END { print $5 }' $L 2>/dev/null)
    if [ $rc -ne $2 ] || ! grep -qF -- "$3" $D/say || [ "$e" != "$4" ]; then
        bad=$((bad + 1)); echo "$1: wanted status $2, \"$3\", log $4; got $rc, log ${e:-nothing}:"; sed 's/^/    /' $D/say
    fi
}
# spec: HYPERVISOR.md -- idle NAME: nothing was started there
idle() { n=$((n + 1)); ! grep -q start $T/did 2>/dev/null || { bad=$((bad + 1)); echo "$1: a rung was started on the target"; }; }

fresh; m climb 1;                                       want "pass" 0 "rung 1: PASS" PASS
n=$((n + 1)); [ "$(tr '\n' ' ' < $T/did)" = "synced start 1 " ] || { bad=$((bad + 1)); echo "pass: did $(cat $T/did)"; }
n=$((n + 1)); cmp -s $T/script $G/build/metal/box/1.out || { bad=$((bad + 1)); echo "pass: the output kept here differs"; }
reset_target; m climb 2;                                want "the next rung" 0 "rung 2: PASS" PASS
m status;                                               want "status" 0 "rung 2: PASS" PASS
fresh; printf 'STEP one\nRUNG FAIL: it broke\n' > $T/script; m climb 1
                                                        want "a rung that fails" 1 "rung 1: FAIL: it broke" FAIL
reset_target; m climb 2;                                want "after a failure" 2 "rung 1 has not passed" FAIL; idle "after a failure"
fresh; printf 'STEP one\nSTEP two\nabout to' > $T/script; echo BBB > $T/session.next; m climb 1
                                                        want "a reset" 1 "rung 1: RESET: in \"two\", last line: about to" RESET
reset_target; m climb 1;                                want "after a reset" 2 "no cause on record" RESET; idle "after a reset"
echo "** bad" > $T/verify; echo 1 > $T/verify.rc; m explain "loose cable"
                                                        want "explain with a damaged disk" 1 "verifyVolume" RESET
reset_target; m explain "loose cable";                  want "explain" 0 "loose cable" EXPLAIN
m climb 1;                                              want "after the cause is known" 0 "rung 1: PASS" PASS
m explain "nothing";                                    want "nothing to explain" 2 "nothing to explain" PASS
fresh; echo BBB > $T/session.next; m climb 1;           want "a reset after the verdict" 1 "rung 1: RESET" RESET
fresh; printf 'STEP one\n' > $T/script; m climb 1;      want "no verdict, no reset" 1 "rung 1: FAIL: it ended without a verdict" FAIL
fresh; echo 3 > $T/gone; m climb 1;                     want "contact lost, and back" 0 "rung 1: PASS" PASS
n=$((n + 1)); grep -q ' LOST ' $L || { bad=$((bad + 1)); echo "contact lost: not in the log"; }
fresh; echo 3 > $T/gone; echo BBB > $T/session.back; m climb 1
                                                        want "contact lost by a reset" 1 "rung 1: RESET" RESET
fresh; echo 99 > $T/gone; m climb 1;                    want "contact lost for good" 4 "power button" LOST
m climb 1;                                              want "climbing while lost" 2 "metal.sh box follow" LOST
echo 0 > $T/gone; m follow;                             want "follow" 0 "rung 1: PASS" PASS
m follow;                                               want "nothing to follow" 2 "nothing to follow" PASS
fresh; sed 's/old/old.panic\
panic=new/' $T/state > $T/state.next; m climb 1;        want "a new panic report" 1 "rung 1: FAIL: new panic report new.panic" FAIL
n=$((n + 1)); [ "$(cat $G/build/metal/box/new.panic 2>/dev/null)" = "text of new.panic" ] || { bad=$((bad + 1)); echo "panic report: not fetched"; }
fresh; echo "hvf: host state differs" > $T/warnings; m climb 1
                                                        want "a kext warning" 1 "rung 1: FAIL: the kext logged: hvf: host state differs" FAIL
fresh; set_state nfs /Users/x/Documents/trees; m climb 1; want "NFS mounted" 2 "NFS is mounted: /Users/x/Documents/trees" ""; idle NFS
fresh; set_state disk0s4 yes; m climb 1;                want "disk0s4 mounted" 2 "disk0s4 is mounted" ""; idle disk0s4
fresh; set_state fusion yes; m climb 1;                 want "Fusion's kexts" 2 "Fusion's kexts are loaded" ""; idle "Fusion's kexts"
fresh; set_state vm yes; m climb 1;                     want "a VM" 2 "a virtual machine is running" ""; idle "a VM"
fresh; set_state qemu yes; m climb 1;                   want "a QEMU" 2 "a QEMU is running" ""; idle "a QEMU"
fresh; set_state power battery; m climb 1;              want "on battery" 2 "not on AC power" ""; idle battery
fresh; echo "not opened" > $T/unlocked; echo 1 > $T/unlocked.rc; m climb 1
                                                        want "not opened" 2 "not opened" ""; idle "not opened"
fresh; m climb 1; touch $T/stale; m climb 1;          want "launch not confirmed" 4 "follow" LOST
m follow;                                               want "old PASS on same boot" 1 "launch" FAIL
fresh; touch $T/noack; m climb 1;                       want "dropped acknowledgement" 4 "follow" LOST
m climb 1;                                              want "cannot replace launch" 2 "follow" LOST
m follow;                                               want "recover launch" 0 "rung 1: PASS" PASS
fresh; touch $T/offline.next; m climb 1;                want "final state unavailable" 4 "follow" LOST
rm "$T/offline"; m follow;                              want "recover final state" 0 "rung 1: PASS" PASS
fresh; echo yes > $T/running; touch $T/noack; m climb 1
m explain "wifi";                                       want "cannot explain away a live run" 2 "follow" LOST
fresh; echo 255 > $T/warnings.rc; m climb 1;            want "lost during warning check" 4 "follow" LOST
fresh; echo 1 > $T/canary.rc.next; m climb 1;           want "canary command failed" 1 "canary" FAIL
fresh; echo 1 > $T/warnings.rc; m climb 1;              want "failed log query" 1 "warnings" FAIL
fresh; echo damaged > $T/canary; m climb 1;             want "canary damaged before" 2 "canary: damaged" ""; idle canary
fresh; passed 1; echo damaged > $T/canary.next; m climb 2;   want "canary damaged by a rung" 1 "rung 2: FAIL: canary: damaged" FAIL
fresh; echo 'rm -f $T/state' > /dev/null; mv $T/state $T/s; m climb 1
                                                        want "a target that does not say" 2 "no answer" ""; idle "no answer"
fresh; m climb 2;                                       want "out of order" 2 "rung 1 has not passed" ""; idle "out of order"
fresh; m climb 9;                                       want "no such rung" 2 "no rung 9" ""; idle "no such rung"
fresh; echo two > $G/kext/a; m climb 1;                 want "uncommitted source" 2 "commit first" ""; idle uncommitted
save; fresh; passed 1; echo three > $G/probe/a; save; m climb 2
                                                        want "another source" 2 "rung 1 has not passed with this kext and probe" PASS; idle "another source"
fresh; passed 1; echo two > $G/tests/a; save; m climb 2; want "a changed script is the same source" 0 "rung 2: PASS" PASS
fresh; mkdir -p $G/build/metal/box/lock; echo $$ > $G/build/metal/box/lock/pid; m climb 1
                                                        want "a second runner" 2 "another runner" ""; idle "a second runner"
echo 99999999 > $G/build/metal/box/lock/pid; m climb 1; want "a dead runner's lock" 0 "rung 1: PASS" PASS
fresh; passed 1 2 3a 3b 4 5 6a 6b; set_state fusion yes; m climb 7a
                                                        want "7a with Fusion's kexts" 0 "rung 7a: PASS" PASS
reset_target; m climb 7a;                               want "7a without them" 2 "Fusion's kexts are not loaded" PASS
m climb 6c;                                             want "6c after 7a" 0 "rung 6c: PASS" PASS
set_state fusion yes; m climb 7b;                       want "7b without a VM" 2 "no virtual machine is running" PASS
# spec: HYPERVISOR.md -- Exercise the laptop-side log filter and launch check without a real kext.
mkdir -p "$T/metal/live.noindex" "$T/bin"
cat > "$T/bin/sudo" <<'F'
#!/bin/sh
[ "$2" = syslog ] || exit 1
cat "$HOME/messages"
exit "$(cat "$HOME/status")"
F
printf '#!/bin/sh\necho AAA\n' > "$T/bin/sysctl"
chmod +x "$T/bin/"*
there() { HOME="$T" PATH="$T/bin:$PATH" sh tools/metal-rung.sh "$@"; }
echo 10 > "$T/metal/5.began"
echo '12 13' > "$T/metal/5.expected"
echo 0 > "$T/status"
printf '10 hvf: loaded\n12 hvf: VMLAUNCH failed, VM-instruction error 7\n13 hvf: unexpected\n' > "$T/messages"
n=$((n + 1))
[ "$(there warnings 5)" = "hvf: unexpected" ] || { echo "hid another warning during log flood"; bad=$((bad+1)); }
echo 1 > "$T/status"
n=$((n + 1))
if there warnings 5 >/dev/null; then echo "ignored syslog failure"; bad=$((bad+1)); fi
echo first > "$T/metal/5.id"
echo "RUNG PASS" > "$T/metal/live.noindex/5.out"
n=$((n + 1))
[ "$(there since 5 0 second)" = "AAA stale" ] || { echo "sent previous launch output"; bad=$((bad+1)); }
echo pending > "$T/metal/5.pid"
n=$((n + 1))
[ "$(there since 5 0 first)" = "AAA pending" ] || { echo "accepted a missing pid"; bad=$((bad+1)); }
[ $bad -eq 0 ] && echo "METAL TEST PASS: $n cases" || { echo "METAL TEST FAIL: $bad of $n"; exit 1; }
