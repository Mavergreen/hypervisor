#!/bin/sh
# platform: macOS-only -- drives 10.9 kext, QEMU, or bare-metal test host
# usage: tools/watch.sh TARGET   (in any terminal; stop it with control-C)
# spec: HYPERVISOR.md -- Shows a rung of tools/metal.sh as it happens: its steps, the workloads as
#   they start and end, the guests' serial consoles from the firmware to the
#   login prompt, and every 5 s the kext's counters. Only reads.
if [ "${1:-}" != there ]; then
    [ -n "${1:-}" ] || { sed -n 2,5p "$0" >&2; exit 2; }
    cd "$(dirname "$0")/.." || exit 1
    HVF_TARGET=$1 exec tools/on.sh "sh -s there" < tools/watch.sh 2> /dev/null
fi
exec /usr/bin/python -u -c '
import glob, os, re, subprocess, time
home = os.path.expanduser("~")
seen, last = {}, None
def files():
    out = sorted(glob.glob(home + "/metal/live.noindex/*.out"), key=os.path.getmtime)
    rungs = [f for f in out if os.path.basename(f) not in ("load.out", "probe.out", "spin.out")][-1:]
    return [("rung", f) for f in rungs] + [("work", home + "/metal/live.noindex/activity"),
        ("alpine", "/private/var/tmp/hvf-alpine-run/console"),
        ("install", "/private/var/tmp/hvf-alpine-install/live"), ("install", "/private/var/tmp/hvf-alpine-install/disk"),
        ("linux", home + "/qemu/out")]
def show(name, path, first):
    try:
        st = os.stat(path)
        at, ino, rest = seen.get(path, (None, None, ""))
        if at is None and first and st.st_mtime < time.time() - 60:
            seen[path] = (st.st_size, st.st_ino, ""); return
        if at is None or ino != st.st_ino or st.st_size < at:
            at, rest = 0, ""
            if first: at = max(0, st.st_size - 2000)
        if st.st_size == at: seen[path] = (at, st.st_ino, rest); return
        f = open(path, "rb"); f.seek(at); data = f.read(); f.close()
    except (IOError, OSError):
        return
    text = re.sub(r"\x1b\[[0-9;?]*[A-Za-z]|\x1b[()=>c78][0-9A-B]?|\r|\0", "", rest + data)
    lines = text.split("\n")
    seen[path] = (at + len(data), st.st_ino, lines.pop())
    for l in lines:
        if l.strip(): print "%-7s| %s" % (name, l[:200])
def counters():
    global last
    p = subprocess.Popen(["sysctl", "kern.hvf"], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    v = dict(l.split(": ", 1) for l in p.communicate()[0].splitlines() if ": " in l)
    if "kern.hvf.entries" not in v: last = None; print "%-7s| not loaded" % "kext"; return
    n, now = int(v["kern.hvf.entries"]), time.time()
    rate = (n - last[0]) / (now - last[1]) if last and n >= last[0] else 0
    last = (n, now)
    print "%-7s| %d guest entries, %d a second; %s kicks; %s self-checks; interrupts off at most %.3f ms" % ("kext", n, rate,
        v.get("kern.hvf.kicks", "?"), v.get("kern.hvf.selfchecks", "?"), int(v.get("kern.hvf.irqoff_max_ns", "0")) / 1e6)
n = 0
while True:
    for name, path in files(): show(name, path, n == 0)
    if n % 5 == 0: counters()
    n += 1; time.sleep(1)
'
