#!/bin/sh
# platform: macOS-only -- drives 10.9 kext, QEMU, or bare-metal test host
# spec: HYPERVISOR.md -- usage (on the host):
#   tests/endurance.sh start MINUTES   run the load in the dev guest, detached
#                                      (BASELINE=N: idle minutes first, 10)
#   tests/endurance.sh status          how far it is
#   tests/endurance.sh report [DIR]    judge it: a line for each condition, then
#                                      ENDURANCE PASS or ENDURANCE FAIL
#   The load is tests/endurance-run.sh; its logs are in the dev guest's
#   ~/endurance.noindex, which report copies to build/endurance first unless given DIR.
set -u
cd "$(dirname "$0")/.." || exit 1
on() { tools/on.sh "$1" 2>/dev/null; }
# spec: HYPERVISOR.md -- The dev guest's clock less this machine's, in seconds, and half the round trip.
host_clock() {
    /usr/bin/python -c '
import subprocess, time
p = subprocess.Popen(["tools/on.sh", "echo; read x; /usr/bin/python -c \"import time; print repr(time.time())\""],
    stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=open("/dev/null", "w"))
p.stdout.readline(); a = time.time(); p.stdin.write("\n"); p.stdin.flush()
t = float(p.stdout.readline()); b = time.time()
print "%d %.3f %.3f" % (a, t - (a + b) / 2, (b - a) / 2)'
}
case ${1:-} in
start)
    m=${2:?MINUTES}
    on 'test ! -e endurance.noindex/running || ! kill -0 $(cat endurance.noindex/running) 2>/dev/null' ||
        { echo "a run is going on"; exit 1; }
    on 'rm -rf endurance.noindex; mkdir endurance.noindex' && on 'cat > endurance.noindex/reference' < alpine/reference || exit 1
    host_clock | on 'cat >> endurance.noindex/host-clock'
    on "cd hvf && { nohup env BASELINE=${BASELINE:-10} sh tests/endurance-run.sh $m > ~/endurance.noindex/run.log 2>&1 < /dev/null & }; sleep 2; kill -0 \$(cat ~/endurance.noindex/running)" ||
        { on 'cat endurance.noindex/run.log'; exit 1; }
    echo "started: $m minutes after ${BASELINE:-10} idle"
    exit ;;
status)
    host_clock | on 'cat >> endurance.noindex/host-clock'
    on 'cd endurance.noindex && cat run.log; cut -d" " -f2,3 results.log | sort | uniq -c; tail -2 probe.log; cat host-clock
        test -e ended && echo ended || echo running'
    exit ;;
report) ;;
*) sed -n 2,11p "$0" >&2; exit 2 ;;
esac

if [ $# -gt 1 ]; then d=$2; else
    d=build/endurance; mkdir -p $d
    host_clock | on 'cat >> endurance.noindex/host-clock'
    on 'tar cf - -C endurance.noindex .' | tar xf - -C $d
fi
cd "$d" || exit 1
bad=0
# spec: HYPERVISOR.md -- check NAME OK TEXT: OK is 0 for a pass
check() { if [ "$2" -eq 0 ]; then echo "PASS: $1: $3"; else echo "FAIL: $1: $3"; bad=1; fi; }
have() { for f in "$@"; do [ -s "$f" ] || return 1; done; }
samples=$(ls sample-*.clock 2>/dev/null | sed 's/[^0-9]//g' | sort -n)
last=$(echo "$samples" | tail -1); last=${last:-none}

[ "$(cat ended 2>/dev/null)" = 0 ]; check ended $? "the run ended by itself, and Alpine powered off cleanly"

t=$(awk 'FILENAME == "reference" { want[$1] = $2; next }
    { n++; if ($3 != 0 || $4 != "RESULT" || $5 != $2 || $6 == "" || $6 != want[$2]) { bad++; if (!first) first = $0 } }
    END { printf "%d %d %s", n, bad, first }' reference results.log 2>/dev/null)
set -- ${t:-0 0}; [ "$1" -gt 0 ] && [ "$2" -eq 0 ]; check results $? "$1 results, $2 wrong ${3:+(first: $(echo "$t" | cut -d' ' -f3-))}"
n=$(grep -c ' compile 0 RESULT ' results.log 2>/dev/null); [ "${n:-0}" -gt 0 ]; check compile $? "${n:-0} compiles finished"
[ -e hvf.log ] && [ ! -s hvf.log ]; check kext-log $? "$(if [ -e hvf.log ]; then echo "$(wc -l < hvf.log | tr -d ' ') warnings $(head -1 hvf.log)"; else echo "no log"; fi)"

w='soft lockup|rcu.*stall|Marking clocksource .* unstable|Marking TSC unstable|hung_task|blocked for more than|I/O error|BUG:|Call Trace|Kernel panic'
have alpine.log console && ! grep -aEq "$w" alpine.log console
check guest-log $? "$(if have alpine.log console; then echo "$(cat alpine.log console | grep -aEc "$w") bad lines $(cat alpine.log console | grep -aEm1 "$w")"; else echo "no log"; fi)"

# spec: HYPERVISOR.md -- Sample 0 is the idle baseline and has no Alpine clock ("-"). A sample that
#   failed, or samples that stop early, would judge less than the whole run.
t=$(for i in $samples; do [ "$i" = 0 ] || tail -1 sample-$i.clock | grep . || echo lost; done | awk -v m="$(cat minutes 2>/dev/null)" '
    NF != 5 { lost++; next }
    { mid = ($2 + $3) / 2; d = $1 - mid; e = ($3 - $2) / 2; s = mid - ($4 + $5) / 2
        if ($1 !~ /\.[0-9]/) coarse = 1
        if (!n) first = mid; last = mid
        if (!n++) { lo = hi = d; slo = shi = s }
        if (d < lo) lo = d; if (d > hi) hi = d; if (s < slo) slo = s; if (s > shi) shi = s; if (e > err) err = e }
    END { short = last - first < 60 * (0.9 * m - 2)
        ok = n >= 2 && !coarse && !lost && !short && err <= 1 && m > 0 && shi - slo <= 0.5 && hi - lo < 4 * m / 240 + 2 * err
        printf "%d %s%s%s%sdrift changed by %.3f s over %d samples (error up to %.3f s); wall against mach clock %.3f s",
            !ok, (n && shi - slo > 0.5) ? "CLOCK INVALID, the dev guest was stepped; " : "", coarse ? "guest clock read in whole seconds; " : "",
            lost ? lost " samples lost; " : "", short ? "the samples do not span the run; " : "", hi - lo, n, err, shi - slo }')
check clock "${t%% *}" "${t#* }"
[ ! -s host-clock ] || awk 'NR == 1 { a = $2; t = $1 } { b = $2; u = $1; e = $3 }
    END { printf "INFO: dev guest against the Mac Pro: %.3f s over %d s (error about %.3f s)\n", b - a, u - t, e }' host-clock

t=$(for i in $samples; do [ "$i" = 0 ] || sed "s/^/$i /" sample-$i.zones; done 2>/dev/null | awk '
    { if ($2 in v) { n[$2]++; if ($3 > v[$2]) up[$2]++ } else { v0[$2] = $3; n[$2] += 0 } v[$2] = $3; z++ }
    END { for (k in n) { if (n[k] >= 2) judged++; if (n[k] >= 2 && up[k] == n[k]) bad = bad " " k "(" v0[k] " to " v[k] ")" }
        printf "%d %d zones judged; grew in every sample:%s", !(judged && bad == ""), judged, (bad == "" ? " none" : bad) }')
check zones "${t%% *}" "${t#* }"

a=$(cat wired.before 2>/dev/null) b=$(cat wired.after 2>/dev/null)
[ -n "$a" ] && [ -n "$b" ] && [ $((b - a)) -le 200 ]; check wired $? "${a:-no} pages before, ${b:-none} after"
# spec: HYPERVISOR.md -- Diagnostic only. vm_stat and zprint are separate, host-wide snapshots.
if have before.zprint after.zprint; then
    awk '$1 == "page_tables" && $2 == 4096 && $7 ~ /^[0-9]+$/ {
        pages[FILENAME] = $7; seen[FILENAME]++
    } END {
        if (seen[ARGV[1]] == 1 && seen[ARGV[2]] == 1) {
            a = pages[ARGV[1]]; b = pages[ARGV[2]]
            printf "INFO: page_tables: %d to %d pages (%+d)\n", a, b, b-a
        }
    }' before.zprint after.zprint
fi
# spec: HYPERVISOR.md -- A probe is due every 60 s. Longer without one could hide a second failure.
t=$(awk -v m="$(cat minutes 2>/dev/null)" '
    { if (!n++) first = $1; else if ($1 - last > gap) gap = $1 - last; last = $1
        if ($2 == "ok") run = 0; else { f++; if (++run > most) most = run } }
    END { ok = n && most < 2 && gap <= 125 && last - first >= 60 * (m - 3)
        printf "%d %d probes over %d s, %d failed, at most %d in a row, at most %d s apart", !ok, n, last - first, f, most, gap }' probe.log 2>/dev/null)
check probe "$(echo "${t:-1}" | cut -d' ' -f1)" "$(echo "${t:-1 no log}" | cut -d' ' -f2-)"

t=$(cat sample-1.hvf sample-$last.hvf 2>/dev/null | awk '/irqoff_hist/ { a = $2; b = $3; c = $4; d = $5; if (!n++) { a0 = a; b0 = b; c0 = c; d0 = d } }
    END { all = a + b + c + d - a0 - b0 - c0 - d0; long = c + d - c0 - d0
        printf "%d %d entries; %d windows over 1 ms (%.4f in 1000), %d of 10 ms or more",
            !(n == 2 && all > 0 && long * 1000 <= all), all, long, all ? long * 1000 / all : 0, d - d0 }')
check irqoff "${t%% *}" "${t#* }"
if [ $bad -eq 0 ]; then echo "ENDURANCE PASS"; else echo "ENDURANCE FAIL"; exit 1; fi
