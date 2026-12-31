#!/bin/sh
# platform: host-agnostic
# spec: HYPERVISOR.md -- Run just the wake path against fake hardware. Never call a real power or kext tool.
set -eu
cd "$(dirname "$0")/.."
D=$(mktemp -d /tmp/hvf-wake.XXXXXX)
trap 'rm -rf "$D"' EXIT
export HOME=$D PATH="$D/bin:$PATH"
mkdir -p "$D/bin" "$D/hvf/tools" "$D/hvf/tests" "$D/hvf/alpine" "$D/hvf/probe"
echo 'disk-read expected' > "$D/hvf/alpine/reference"
echo 'wired_settle() { :; }' > "$D/hvf/tools/wired.sh"
cat > "$D/bin/stub" <<'F'
#!/bin/sh
case ${0##*/} in
sysctl)
    case $2 in
    kern.waketime) echo '{ sec = 2147483647, usec = 0 }' ;;
    hw.model) echo demo ;;
    kern.bootsessionuuid) echo BOOT ;;
    esac ;;
sudo)
    echo "$*" >> "$HOME/log"
    case $2 in
    kextunload) rm -f "$HOME/loaded" ;;
    ./probe/hvf_probe) echo "ALL PASS" ;;
    esac ;;
make) touch "$HOME/loaded" ;;
kextstat) [ ! -f "$HOME/loaded" ] || echo dev.mavergreen.hypervisor ;;
vm_stat) echo 'Pages wired down: 100.' ;;
sleep) /bin/sleep 0.1 ;;
esac
exit 0
F
chmod +x "$D/bin/stub"
for c in sudo sysctl make kextstat vm_stat sleep caffeinate pmset; do ln -s stub "$D/bin/$c"; done
cat > "$D/hvf/probe/hvf_probe" <<'F'
#!/bin/sh
echo "hvf_probe $*" >> "$HOME/log"
echo "ALL PASS"
F
chmod +x "$D/hvf/probe/hvf_probe"
cat > "$D/hvf/tools/alpine.sh" <<'F'
echo "alpine $*" >> "$HOME/log"
case $1 in
up) [ ! -f "$HOME/refuse" ] || exit 3
    touch "$HOME/up"
    [ ! -f "$HOME/timeout" ] || exit 1 ;;
kill|down) rm -f "$HOME/up" ;;
ssh) echo 'RESULT disk-read wrong' ;;
esac
F
echo 'echo workloads >> "$HOME/log"' > "$D/hvf/tests/alpine-work.sh"
cp tools/metal-rung.sh "$D/hvf/tools/"
sh tools/metal-rung.sh start 7c first
n=0
until grep -q '^RUNG FAIL:' "$D/metal/live.noindex/7c.out"; do
    n=$((n + 1)); [ "$n" -lt 100 ] || exit 1
    sleep 1
done
sh tools/metal-rung.sh since 7c 0 first | grep -q '^RUNG FAIL: .*disk'
[ "$(sh tools/metal-rung.sh since 7c 0 old)" = 'BOOT stale' ]
grep -q 'hvf_probe 100' "$D/log"
grep -q '^workloads$' "$D/log"
grep -q '^RUNG FAIL: .*disk' "$D/metal/live.noindex/7c.out"
test ! -e "$D/up"
test ! -e "$D/loaded"
touch "$D/timeout"
sh tools/metal-rung.sh run 7c test && exit 1
grep -q '^RUNG FAIL: Alpine up' "$D/metal/live.noindex/7c.out"
test ! -e "$D/up"
touch "$D/refuse" "$D/up"
sh tools/metal-rung.sh run 7c test && exit 1
test -e "$D/up"
echo "METAL WAKE TEST PASS"
