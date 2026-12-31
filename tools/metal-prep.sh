#!/bin/sh
# platform: macOS-only -- drives 10.9 kext, QEMU, or bare-metal test host
# usage: tools/metal-prep.sh TARGET check|on|off
# spec: HYPERVISOR.md -- The state a machine must be in for tools/metal.sh. check changes nothing.
#   on makes these changes, and off undoes them, each only if on made it:
#   /etc/fstab   NFS lines commented out (original in /etc/fstab.hvf-metal),
#                and those volumes unmounted
#   Fusion       its services stopped, so that its kexts unload
#   /etc/hvf-metal-ok   written: the real kext may be loaded here
#   ~/metal/canary      2 GB to be compared after every rung
#   off leaves ~/hvf, ~/qemu, ~/alpine and the logs in ~/metal. Both may be repeated.
F=/etc/fstab B=/etc/fstab.hvf-metal OK=/etc/hvf-metal-ok M=${HOME:?}/metal
SERVICES="/Applications/VMware Fusion.app/Contents/Library/services/services.sh"
if [ "${1:-}" != there ]; then
    case ${2:-} in check|on|off) ;; *) sed -n 2,11p "$0" >&2; exit 2 ;; esac
    cd "$(dirname "$0")/.." || exit 1
    HVF_TARGET=$1 exec tools/on.sh "sh -s there $2" < tools/metal-prep.sh
fi
nfs() { mount | awk '/\(nfs/ { print $3 }'; }
fusion() { kextstat | grep -q com.vmware.kext; }
# spec: HYPERVISOR.md -- line GOOD NAME TEXT
line() { if [ "$1" -eq 0 ]; then echo "ok    $2: $3"; else echo "NOT   $2: $3"; bad=1; fi; }
bad=0
check() {
    v=$(nfs | tr '\n' ' ');  [ -z "$v" ]; line $? nfs "${v:-none mounted}"
    v=$(grep -v '^#' $F 2> /dev/null | grep -c '[[:space:]]nfs[[:space:]]'); [ "${v:-0}" -eq 0 ]; line $? fstab "${v:-0} NFS lines"
    ! mount | grep -q '^/dev/disk0s4 '; line $? disk0s4 "$(mount | grep '^/dev/disk0s4 ' || echo 'not mounted')"
    ! fusion || false; line $? Fusion "$(kextstat | grep -c com.vmware.kext) kexts loaded"
    v=$(ps -axo comm | grep -E 'vmware-vmx|VBoxHeadless|VirtualBoxVM|qemu-system' | grep -v grep); [ -z "$v" ]; line $? machines "${v:-none running}"
    pmset -g ps | grep -q 'AC Power'; line $? power "$(pmset -g ps | head -1)"
    [ "$(cat $OK 2> /dev/null)" = "$(sysctl -n hw.model)" ]; line $? lock "$OK $(cat $OK 2> /dev/null || echo missing)"
    [ -s $M/canary ] && [ -s $M/canary.sum ]; line $? canary "$(ls -l $M/canary 2> /dev/null | awk '{ print $5 }') bytes"
    ! kextstat | grep -q dev.mavergreen.hypervisor || false; line $? hvf "$(kextstat | grep -c dev.mavergreen.hypervisor) kexts of ours loaded"
    v=$(df -g / | awk 'NR == 2 { print $4 }'); [ "$v" -ge 10 ]; line $? space "$v GB free"
    v=$(who | grep console); [ -z "$v" ] || echo "note  someone is logged in at the console: $v"
}
case $2 in
check) check; exit $bad ;;
on)
    model=$(sysctl -n hw.model) || exit 1
    if [ "$model" != MacBookPro10,1 ] && ! sysctl -n machdep.cpu.features | tr ' ' '\n' | grep -qx VMM; then
        echo "refusing automatic preparation on $model" >&2
        exit 1
    fi
    mkdir -p "$M" || exit 1
    if [ ! -e "$M/canary.created" ] && { [ -e "$M/canary" ] || [ -e "$M/canary.sum" ]; }; then
        echo "refusing to overwrite an existing canary" >&2
        exit 1
    fi
    if [ -e "$B" ] && [ ! -e "$M/fstab.saved" ]; then
        echo "refusing to reuse an existing $B" >&2
        exit 1
    fi
    if [ ! -e $B ] && grep -v '^#' $F 2> /dev/null | grep -q '[[:space:]]nfs[[:space:]]'; then
        sudo -n cp -p $F $B && touch "$M/fstab.saved" && sudo -n sed -i '' '/^#/!s/^\(.*[[:space:]]nfs[[:space:]].*\)$/#hvf-metal# \1/' $F || exit 1
        echo "did: NFS lines in $F commented out; the original is $B"
        sudo -n automount -vc > /dev/null 2>&1
    fi
    for v in $(nfs); do sudo -n umount "$v" && echo "did: unmounted $v" || echo "in use: $v (someone has a file or a shell there)"; done
    if kextstat | grep -q dev.mavergreen.hypervisor; then sudo -n kextunload -b dev.mavergreen.hypervisor && echo "did: our own kext unloaded"; fi
    if fusion; then sudo -n "$SERVICES" --stop > $M/fusion.log 2>&1 && touch "$M/fusion.stopped" || exit 1; echo "did: Fusion's services stopped"; fi
    if [ ! -e "$OK" ]; then
        echo "$model" | sudo -n tee "$OK" > /dev/null || exit 1
        touch "$M/unlock.created" && sudo -n chmod 644 "$OK" || exit 1
        echo "did: wrote $OK"
    fi
    if [ ! -s $M/canary.sum ]; then
        touch "$M/canary.created" || exit 1
        # spec: HYPERVISOR.md -- The sum is of what was written, not of what the disk gives back.
        head -c 2147483648 /dev/zero | openssl enc -aes-128-ofb -K 00000000000000000000000000000003 \
            -iv 00000000000000000000000000000000 | tee $M/canary | shasum -a 256 > $M/canary.new
        [ "$(ls -l $M/canary | awk '{ print $5 }')" = 2147483648 ] || { echo "the canary was not written"; exit 1; }
        mv $M/canary.new $M/canary.sum; echo "did: wrote $M/canary"
    fi
    check; exit $bad ;;
off)
    if kextstat | grep -q dev.mavergreen.hypervisor; then
        sudo -n kextunload -b dev.mavergreen.hypervisor || exit 1
        echo "undid: our kext unloaded"
    fi
    if [ -e "$M/fstab.saved" ]; then
        sudo -n cp -p "$B" "$F" || exit 1
        sudo -n automount -vc > /dev/null 2>&1 || exit 1
        sudo -n rm "$B" && rm "$M/fstab.saved" || exit 1
        echo "undid: $F is the original again"
    fi
    if [ -e "$M/fusion.stopped" ]; then
        sudo -n "$SERVICES" --start >> "$M/fusion.log" 2>&1 || exit 1
        rm "$M/fusion.stopped" || exit 1
        echo "undid: Fusion's services started"
    fi
    if [ -e "$M/unlock.created" ]; then
        sudo -n rm -f "$OK" && rm "$M/unlock.created" || exit 1
        echo "undid: removed $OK"
    fi
    if [ -e "$M/canary.created" ]; then
        rm -f "${M:?}/canary" "$M/canary.sum" "$M/canary.created" || exit 1
        echo "undid: removed the canary"
    fi ;;
esac
