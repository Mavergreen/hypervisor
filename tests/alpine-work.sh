#!/bin/sh
# platform: macOS-only -- drives 10.9 kext, QEMU, or bare-metal test host
# usage: tests/alpine-work.sh ACCEL [--record] [NAME...]   (on the host)
#        tests/alpine-work.sh --self-test
# spec: HYPERVISOR.md -- Boots the test image under ACCEL (tcg or hvf), runs the workloads and
#   compares each result with alpine/reference. --record (tcg only) writes the
#   reference instead. Ends with WORK PASS, or WORK FAIL and exit status 1.
set -eu
cd "$(dirname "$0")/.."
NAMES="boot disk-read disk-write disk-reread net-in net-out net-real compile"
REF=${REF:-alpine/reference} IMAGE=${IMAGE:-alpine/image} WORK=/work LIMIT=
D=${ALPINE_DIR:-$HOME/vm-scratch/hvf-alpine}
R=/private/var/tmp/hvf-alpine-run
bad=0 skipped=
fail() { echo "FAIL $1: $2"; bad=$((bad + 1)); }
pinned() { awk -v n="$1" '$2 == n { print $1 }' alpine/pins; }
# spec: HYPERVISOR.md -- judge NAME STATUS OUTPUT SECONDS: does the output hold exactly the one right line?
judge() {
    b=$bad; judge_it "$@"
    if [ $b -eq $bad ]; then activity end $1 $4 ok; else activity end $1 $4 FAIL; fi
}
judge_it() {
    if [ $2 -eq 142 ]; then fail $1 "no answer within $4 s"; return; fi
    if [ $2 -ne 0 ]; then fail $1 "exit status $2: $(echo "$3" | tail -3)"; return; fi
    case $1,$3 in net-real,"SKIP net-real "*)
        echo "**** $3 ****"; skipped=" (net-real SKIPPED: it still needs one real pass)"; return ;;
    esac
    k=$(echo "$3" | grep -c '^RESULT ' || true)
    if [ $k -ne 1 ]; then fail $1 "$k result lines"; return; fi
    v=$(echo "$3" | sed -n "s/^RESULT $1 \([^ ][^ ]*\)\$/\1/p")
    if [ -z "$v" ]; then fail $1 "bad line: $(echo "$3" | grep '^RESULT ')"; return; fi
    if [ -n "$record" ]; then echo "$1 $v" >> "$REF.new"; echo "recorded $1 $v ($4 s)"; return; fi
    want=$(awk -v n="$1" '$1 == n { print $2 }' "$REF" 2>/dev/null || true)
    if [ -z "$want" ]; then fail $1 "no reference"
    elif [ "$v" != "$want" ]; then fail $1 "got $v, reference $want"
    else echo "ok $1 ($4 s)"; fi
}
timed() { perl tools/timed.pl "$@"; }
# spec: HYPERVISOR.md -- For tools/watch.sh, where there is a ~/metal/live.noindex: what is going on now.
activity() { tools/alpine.sh on $accel "[ ! -d \$HOME/metal/live.noindex ] || echo \"\$(date +%T) $*\" >> \$HOME/metal/live.noindex/activity" || true; }
# spec: HYPERVISOR.md -- work NAME LIMIT [ARGS]: run /work/NAME in the guest and judge it.
work() {
    n=$1 l=${LIMIT:-$2}; shift 2
    activity start $n
    t=$(date +%s) rc=0
    out=$(timed $l tools/alpine.sh ssh $accel "$WORK/$n $*" < /dev/null 2>&1) || rc=$?
    [ $rc -eq 142 ] || l=$(($(date +%s) - t))
    judge $n $rc "$out" $l
}
finish() {
    if [ $bad -eq 0 ]; then echo "WORK PASS$skipped [$accel]"; else echo "WORK FAIL: $bad [$accel]"; exit 1; fi
}

record=
if [ "${1:-}" = --self-test ]; then
    accel=tcg REF=$(mktemp /tmp/alpine-ref.XXXXXX) WORK=/tmp/t
    mine=
    trap '[ -z "$mine" ] || tools/alpine.sh kill tcg; kill $nc 2>/dev/null || true; rm -f "$REF"' EXIT
    nc=
    printf '%s 42\n' silent dies twice sleeps right wrong > "$REF"
    ok=0
    expect() { if echo "$2" | grep -q "$1"; then ok=$((ok + 1)); else echo "self-test: wanted '$1', got: $2"; fi; }
    nc -l 127.0.0.1 2222 > /dev/null & nc=$!
    sleep 1
    # spec: HYPERVISOR.md -- Look without connecting: nc -l serves one connection, then ends.
    expect 'port 2222 is taken' "$(tools/alpine.sh up tcg 2>&1)"
    kill $nc 2>/dev/null || true; nc=
    rc=0; tools/alpine.sh up tcg || rc=$?
    [ $rc -eq 3 ] || mine=1; [ $rc -eq 0 ] || exit 1
    expect 'QEMU from an earlier up is running' "$(tools/alpine.sh up tcg 2>&1)"
    # spec: HYPERVISOR.md -- A run that is refused must leave the guest it found alone.
    expect '^FAIL boot' "$(REF=alpine/reference sh tests/alpine-work.sh tcg disk-read 2>&1)"
    expect alive "$(tools/alpine.sh ssh tcg echo alive 2>&1)"
    sed 's/^[0-9a-f]\{8\}/00000000/' alpine/image > "$REF.image"
    expect '^FAIL image' "$(IMAGE=$REF.image REF=alpine/reference sh tests/alpine-work.sh tcg disk-read 2>&1)"
    rm "$REF.image"
    tools/alpine.sh ssh tcg 'mkdir /tmp/t; cd /tmp/t
        w() { { echo "#!/bin/sh"; echo "$2"; } > $1; chmod 755 $1; }
        w silent ":"; w dies "echo RESULT dies 42; exit 1"; w twice "echo RESULT twice 42; echo RESULT twice 42"
        w sleeps "sleep 60; echo RESULT sleeps 42"; w right "echo RESULT right 42"
        w wrong "echo RESULT wrong 41"; w unknown "echo RESULT unknown 42"'
    expect '^FAIL silent: 0 result lines' "$(work silent 30)"
    expect '^FAIL dies: exit status 1' "$(work dies 30)"
    expect '^FAIL twice: 2 result lines' "$(work twice 30)"
    t0=$(date +%s)
    expect '^FAIL sleeps: no answer within 5 s' "$(work sleeps 5)"
    expect prompt "$([ $(($(date +%s) - t0)) -lt 15 ] && echo prompt || echo "took $(($(date +%s) - t0)) s")"
    expect '^FAIL unknown: no reference' "$(work unknown 30)"
    expect '^FAIL wrong: got 41, reference 42' "$(work wrong 30)"
    expect '^ok right' "$(work right 30)"
    expect '^WORK FAIL: 1 .*status 1$' "$(work wrong 30 >/dev/null; rc=0; o=$(finish) || rc=$?; echo "$o status $rc")"
    [ $ok -eq 14 ] && echo "SELF-TEST PASS" || { echo "SELF-TEST FAIL: $ok of 14"; exit 1; }
    exit 0
fi

accel=${1:-}
case $accel in tcg|hvf) shift ;; *) sed -n 2,7p "$0" >&2; exit 2 ;; esac
if [ "${1:-}" = --record ]; then
    [ $accel = tcg ] || { echo "only tcg makes a reference" >&2; exit 2; }
    record=1; shift; rm -f "$REF.new"
fi
asked=" ${*:-$NAMES} "
for n in $asked; do
    case " $NAMES " in *" $n "*) ;; *) echo "no workload $n; there are: $NAMES" >&2; exit 2 ;; esac
done
want() { case $asked in *" $1 "*) return 0 ;; *) return 1 ;; esac; }

# spec: HYPERVISOR.md -- The image is the pinned artifact: a rebuilt one may hold other packages,
#   and then alpine/reference says nothing about it.
if [ $accel = tcg ]; then dir=$D; else dir='$HOME/alpine'; fi
if [ -n "$record" ]; then cp "$D/SHA256SUMS" "$IMAGE"; cp "$D/packages" alpine/packages; fi
tools/alpine.sh on $accel "cd $dir && echo '$(cat "$IMAGE")' | shasum -s -a 256 -c -" ||
    { fail image "not the one $IMAGE names; after a rebuild, record the reference again"; finish; }

www= mine=
trap 'if [ -n "$www" ]; then tools/alpine.sh on $accel "kill \$(cat $R/www.pid)" || true; fi
      [ -z "$mine" ] || tools/alpine.sh kill $accel || true' EXIT
trap 'exit 1' INT TERM
activity start boot
rc=0; tools/alpine.sh up $accel || rc=$?
[ $rc -eq 3 ] || mine=1     # a guest that was there before is not ours to stop
[ $rc -eq 0 ] || { fail boot "it did not come up"; finish; }
if want disk-read; then work disk-read 1800; fi
if want disk-write || want disk-reread; then work disk-write 1800; fi
if want disk-reread; then
    if tools/alpine.sh reboot $accel; then work disk-reread 1800
    else fail disk-reread "it did not come back from a reboot"; finish; fi
fi
if want net-in; then    # 8 MiB in through the forwarded port
    if [ $accel = tcg ]; then f=$D/big.bin; else f='$HOME/alpine/big.bin'; fi
    activity start net-in
    t=$(date +%s) rc=0
    out=$(timed 900 tools/alpine.sh send $accel "head -c 8388608 $f" \
        'a=$(sha256sum) && echo "RESULT net-in ${a%% *}"' 2>&1 < /dev/null) || rc=$?
    judge net-in $rc "$out" $(($(date +%s) - t))
fi
if want net-out; then
    if [ $accel = tcg ]; then dir=$D py=$PWD/tools/www.py; else dir='$HOME/alpine' py='$HOME/hvf/tools/www.py'; fi
    www=1
    port=$(tools/alpine.sh on $accel "cd $dir && { nohup /usr/bin/python $py $R/port > $R/www.log 2>&1 < /dev/null & }
        echo \$! > $R/www.pid
        n=0; until [ -s $R/port ] || [ \$n -ge 30 ]; do sleep 1; n=\$((n + 1)); done
        curl -sfI http://127.0.0.1:\$(cat $R/port)/big.bin > /dev/null && cat $R/port") || port=
    if [ -n "$port" ]; then work net-out 1800 $port; else fail net-out "the web server did not start"; fi
fi
if want net-real; then work net-real 900; fi
if want compile; then work compile 5400; fi
if want boot; then
    cs=$(tools/alpine.sh ssh $accel cat /sys/devices/system/clocksource/clocksource0/current_clocksource) || cs=none
    rc=0; out=$(tools/alpine.sh down $accel 2>&1) || rc=$?
    case $accel,$cs in
    tcg,*|hvf,tsc|hvf,tsc-early) judge boot $rc "$out
RESULT boot clean" 0 ;;
    *) fail boot "clocksource is $cs" ;;
    esac
fi
if [ -n "$record" ] && [ $bad -eq 0 ]; then
    if want disk-read && ! grep -qx "disk-read $(pinned big.bin),$(pinned data.img)" "$REF.new"; then
        fail disk-read "not what alpine/pins says"; finish; fi
    mv "$REF.new" "$REF"
fi
finish
