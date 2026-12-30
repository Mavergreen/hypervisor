#!/bin/sh
# platform: macOS-only -- drives 10.9 kext, QEMU, or bare-metal test host
# usage: tools/metal.sh TARGET climb RUNG     run one rung there, judge and record it
#        tools/metal.sh TARGET follow         take up a rung whose runner or contact was lost
#        tools/metal.sh TARGET explain TEXT   record why it reset; then
#                                             the ladder may go on
#        tools/metal.sh TARGET status         the log's last lines
# spec: HYPERVISOR.md -- TARGET is what HVF_TARGET means to tools/on.sh. Rungs: 1 2 3a 3b 4 5 6a 6b 6c
#   7a 7b 7c; tools/metal-rung.sh says what each does. Nothing is ever retried
#   here. The log is build/metal/TARGET/log, a line for each event: time, rung,
#   hash of the kext's and probe's source, the target's boot session, event, text.
#   Exit status: 0 passed, 1 failed or reset, 2 refused, 4 contact lost.
set -u
cd "$(dirname "$0")/.." || exit 1
RUNGS="1 2 3a 3b 4 5 6a 6b 6c 7a 7b 7c"
usage() { sed -n 2,6p "$0" >&2; exit 2; }
target=${1:-} cmd=${2:-}
[ -n "$target" ] && [ -n "$cmd" ] || usage
shift 2
export HVF_TARGET=$target
S=build/metal/$target L=build/metal/$target/log
mkdir -p "$S"

# spec: HYPERVISOR.md -- at VERB ARGS: asks tools/metal-rung.sh there. Sent along, so it needs no tree.
at() { tools/on.sh "sh -s $*" < tools/metal-rung.sh 2> /dev/null; }
refuse() { echo "refused: $*"; exit 2; }
hash() { for d in kext shim common probe; do git rev-parse HEAD:$d || exit 1; done | shasum | cut -c1-12; }
# spec: HYPERVISOR.md -- note EVENT TEXT: on disk before anything else happens.
note() {
    echo "$(date +%Y-%m-%dT%H:%M:%S) $rung $src $session $1 $2" >> $L
    /usr/bin/python -c 'import fcntl, sys; fcntl.fcntl(open(sys.argv[1], "a"), 51)' $L 2> /dev/null || sync
    case $1 in PASS|FAIL|RESET|LOST) echo "rung $rung: $1${2:+: $2}" ;; esac
}
last() { awk -v f="$1" 'END { print $f }' $L 2> /dev/null; }
# spec: HYPERVISOR.md -- The latest event of rung $1 with this source.
result() { awk -v r="$1" -v h="$src" '$2 == r && $3 == h && $5 != "EXPLAIN" { e = $5 } END { print e }' $L 2> /dev/null; }
before() {
    case $1 in
    1) ;; 2) echo 1 ;; 3a) echo 2 ;; 3b) echo 3a ;; 4) echo 3b ;; 5) echo 4 ;; 6a) echo 5 ;; 6b) echo 6a ;; *) echo 6b ;;
    esac
}
minutes() { case $1 in 1|2|3a|3b) echo 20 ;; 4) echo 240 ;; 5) echo 45 ;; 6a) echo 90 ;; 6b) echo 240 ;; 6c) echo 300 ;; *) echo 180 ;; esac; }
get() { sed -n "s/^$1=//p" "$2"; }

one_runner() {
    if ! mkdir $S/lock 2> /dev/null; then
        p=$(cat $S/lock/pid 2> /dev/null)
        [ -z "$p" ] || ! kill -0 "$p" 2> /dev/null || refuse "another runner is at work, pid $p"
    fi
    echo $$ > $S/lock/pid
    trap 'rm -rf $S/lock' EXIT
    trap 'exit 1' INT TERM
}

fetch_panics() {        # the reports that $S/before does not list
    new=
    for p in $(get panic "$1"); do
        get panic $S/before | grep -qxF "$p" && continue
        at panic "$p" > "$S/$p"; new="$new $p"
    done
}
reset() {
    step=$(tr -d '\000\r' < $out | sed -n 's/^STEP //p' | tail -1)
    line=$(tr -d '\000\r' < $out | grep . | tail -1 | cut -c1-200)
    # spec: HYPERVISOR.md -- The report is written while the system starts, perhaps after sshd.
    new= n=0
    while [ $n -lt "${METAL_PANIC:-12}" ] && [ -z "$new" ]; do
        at state > $S/now && fetch_panics $S/now
        n=$((n + 1)); [ -n "$new" ] || sleep "${METAL_POLL:-5}"
    done
    echo
    note RESET "in \"$step\", last line: $line${new:+; report$new}"
    echo "Find the cause, then: tools/metal.sh $target explain TEXT"
    exit 1
}
uncertain() {
    note LOST "$1"
    echo "Check the detached job: tools/metal.sh $target follow"
    exit 4
}
fail() { note FAIL "$1"; exit 1; }

# spec: HYPERVISOR.md -- Follows the rung's output there until it ends, then judges.
follow() {
    out=$S/$rung.out quiet_since= lost= end=$(($(date +%s) + $(minutes $rung) * 60))
    while :; do
        got=$(wc -c < $out | tr -d ' ')
        if at since $rung $got $attempt > $S/poll && [ -s $S/poll ]; then
            read now running < $S/poll
            quiet_since=
            tail -n +2 $S/poll | tee -a $out
            [ "$now" = "$session" ] || reset
            case $running in
            stale) fail "no matching launch on target" ;;
            yes|no) ;;
            *) uncertain "unknown launch state" ;;
            esac
            [ "$running" != no ] || break
        else
            t=$(date +%s); quiet_since=${quiet_since:-$t}
            if [ -z "$lost" ] && [ $((t - quiet_since)) -ge "${METAL_LOST:-120}" ]; then
                lost=1
                note LOST "last line: $(tail -1 $out | cut -c1-200)"
                echo "If it does not come back by itself, someone must hold its power button."
            fi
            if [ $((t - quiet_since)) -ge "${METAL_WAIT:-1800}" ]; then
                echo "Still no contact. Once there is: tools/metal.sh $target follow"; exit 4
            fi
        fi
        [ $(date +%s) -lt $end ] || uncertain "no verdict within $(minutes $rung) minutes; it may still run there"
        sleep "${METAL_POLL:-5}"
    done
    v=$(tail -1 $out)
    case $v in
    "RUNG PASS") ;;
    "RUNG FAIL: "*) fail "${v#RUNG FAIL: }" ;;
    *) fail "it ended without a verdict, after: $v" ;;
    esac
    at state > $S/now || uncertain "no answer after the rung"
    [ "$(get session $S/now)" = "$session" ] || reset
    fetch_panics $S/now
    [ -z "$new" ] || fail "new panic report$new"
    w=$(at warnings $rung) || {
        [ $? -ne 255 ] || uncertain "lost contact checking warnings"
        fail "no answer about warnings"
    }
    [ -z "$w" ] || fail "the kext logged: $(echo "$w" | head -1)"
    c=$(at canary) || {
        [ $? -ne 255 ] || uncertain "lost contact checking canary"
        fail "canary command failed"
    }
    [ "$c" = ok ] || fail "canary: ${c:-no answer}"
    note PASS ""
}

case $cmd in
climb)
    rung=${1:-}
    case " $RUNGS " in *" $rung "*) ;; *) refuse "no rung $rung; there are: $RUNGS" ;; esac
    one_runner
    what="Makefile alpine common kext probe shim tests tools"
    [ -z "$(git status --porcelain -- $what 2> /dev/null)" ] || refuse "commit first: the log has to name the source"
    src=$(hash) || refuse "no source hash"
    case $(last 5) in
    START|LOST) refuse "rung $(last 2) has no result yet: tools/metal.sh $target follow" ;;
    RESET) refuse "the reset in rung $(last 2) has no cause on record: tools/metal.sh $target explain TEXT" ;;
    esac
    p=$(before $rung)
    [ -z "$p" ] || [ "$(result $p)" = PASS ] || refuse "rung $p has not passed with this kext and probe"
    at state > $S/before && session=$(get session $S/before) && [ -n "$session" ] && [ -n "$(get power $S/before)" ] ||
        refuse "no answer from $target"
    x=$(get nfs $S/before);     [ -z "$x" ] || refuse "NFS is mounted: $x"
    [ "$(get disk0s4 $S/before)" = no ] || refuse "disk0s4 is mounted"
    [ "$(get qemu $S/before)" = no ] || refuse "a QEMU is running"
    [ "$(get power $S/before)" = AC ] || refuse "not on AC power"
    f=$(get fusion $S/before) v=$(get vm $S/before)
    case $rung in
    7a|7b) [ "$f" = yes ] || refuse "Fusion's kexts are not loaded" ;;
    7c) ;;
    *) [ "$f" = no ] || refuse "Fusion's kexts are loaded" ;;
    esac
    case $rung,$v in
    7b,yes|[!7]*,no|7[ac],no) ;;
    7b,*) refuse "no virtual machine is running" ;;
    *) refuse "a virtual machine is running" ;;
    esac
    c=$(at canary) || {
        [ $? -ne 255 ] || uncertain "lost contact checking canary"
        fail "canary command failed"
    }
    [ "$c" = ok ] || refuse "canary: ${c:-no answer}"
    tools/guesttest.sh all HVF_VMX_IMPL=real > $S/build.out 2>&1 || refuse "it does not build there: $(tail -1 $S/build.out)"
    x=$(at unlocked) || refuse "${x:-no answer about the lock}"
    : > $S/$rung.out
    attempt=$(uuidgen) || refuse "cannot name this launch"
    note START "$(git rev-parse --short HEAD) $attempt"
    at start $rung $attempt > /dev/null || uncertain "launch not confirmed"
    follow ;;
follow)
    one_runner
    case $(last 5) in START|LOST) ;; *) refuse "nothing to follow" ;; esac
    rung=$(last 2) src=$(last 3) session=$(last 4)
    attempt=$(awk '$5 == "START" { id=$7 } END { print id }' "$L")
    case $attempt in ''|*[!A-Fa-f0-9-]*) refuse "no valid launch identifier" ;; esac
    follow ;;
explain)
    [ -n "${1:-}" ] || usage
    one_runner
    case $(last 5) in
    RESET) ;;
    LOST) refuse "settle the detached job first: tools/metal.sh $target follow" ;;
    *) refuse "nothing to explain" ;;
    esac
    rung=$(last 2) src=$(last 3) session=$(last 4)
    v=$(at verify) || { echo "diskutil verifyVolume / on $target: ${v:-no answer}"; exit 1; }
    note EXPLAIN "$*"
    echo "recorded: $*" ;;
status)
    [ -s $L ] || { echo "no rung yet"; exit; }
    tail -15 $L
    echo "last: rung $(last 2): $(last 5)" ;;
*) usage ;;
esac
