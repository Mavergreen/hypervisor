#!/bin/sh
# platform: host-agnostic
# spec: HYPERVISOR.md -- Test ownership and cleanup in a scratch directory, with no privileges.
set -eu
cd "$(dirname "$0")/.."
D=$(mktemp -d /tmp/hvf-prep.XXXXXX)
trap 'rm -rf "$D"' EXIT
export HOME=$D PATH="$D/bin:$PATH"
mkdir "$D/bin" "$D/metal"
sed -e 's|/etc/|$HOME/|g' -e 's|^SERVICES=.*|SERVICES=services|' tools/metal-prep.sh > "$D/prep"
cat > "$D/bin/stub" <<'F'
#!/bin/sh
case ${0##*/} in
sysctl) case $2 in hw.model) cat "$HOME/model" ;; esac ;;
sudo)
    echo "$*" >> "$HOME/actions"
    [ -f "$HOME/allow" ] || exit 1
    shift
    case $1 in
    cp|rm) "$@" ;;
    automount|services) exit 0 ;;
    *) exit 1 ;;
    esac ;;
esac
exit 0
F
chmod +x "$D/bin/stub"
for f in sysctl sudo kextstat mount; do ln -s stub "$D/bin/$f"; done
echo user > "$D/metal/canary.sum"
echo MacPro6,1 > "$D/model"
if sh "$D/prep" there on > "$D/output" 2>&1; then exit 1; fi
grep -q MacPro6,1 "$D/output"
test ! -e "$D/actions"
echo MacBookPro10,1 > "$D/model"
cp "$D/model" "$D/hvf-metal-ok"
echo user > "$D/metal/canary"
echo user > "$D/metal/canary.sum"
echo user > "$D/fstab.hvf-metal"
sh "$D/prep" there off
test ! -e "$D/actions"
grep -qx user "$D/metal/canary"
grep -qx user "$D/metal/canary.sum"
touch "$D/metal/fusion.stopped"
if sh "$D/prep" there off; then exit 1; fi
test -e "$D/metal/fusion.stopped"
touch "$D/allow" "$D/metal/unlock.created" "$D/metal/fstab.saved" "$D/metal/canary.created"
sh "$D/prep" there off
test ! -e "$D/hvf-metal-ok"
test ! -e "$D/metal/canary"
test ! -e "$D/metal/canary.sum"
test ! -e "$D/metal/fusion.stopped"
grep -qx user "$D/fstab"
sh "$D/prep" there off
echo "METAL PREP TEST PASS"
