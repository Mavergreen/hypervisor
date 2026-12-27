#!/bin/sh
# usage: tools/metal-prep.sh TARGET check|on|off
# The state a machine must be in for tools/metal.sh. check changes nothing.
# on makes these changes, and off undoes them, each only if on made it:
#   /etc/fstab   NFS lines commented out (original in /etc/fstab.hvf-metal),
#                and those volumes unmounted
#   Fusion       its services stopped, so that its kexts unload
#   /etc/hvf-metal-ok   written: the real kext may be loaded here
#   ~/metal/canary      2 GB to be compared after every rung
# off leaves ~/hvf, ~/qemu, ~/alpine and the logs in ~/metal. Both may be repeated.
F=/etc/fstab B=/etc/fstab.hvf-metal OK=/etc/hvf-metal-ok M=${HOME:?}/metal
SERVICES="/Applications/VMware Fusion.app/Contents/Library/services/services.sh"
if [ "${1:-}" != there ]; then
    case ${2:-} in check|on|off) ;; *) sed -n 2,11p "$0" >&2; exit 2 ;; esac
    cd "$(dirname "$0")/.." || exit 1
    HVF_TARGET=$1 exec tools/on.sh "sh -s there $2" < tools/metal-prep.sh
fi
nfs() { mount | awk '/\(nfs/ { print $3 }'; }
fusion() { kextstat | grep -q com.vmware.kext; }
# line GOOD NAME TEXT
line() { if [ "$1" -eq 0 ]; then echo "ok    $2: $3"; else echo "NOT   $2: $3"; bad=1; fi; }
bad=0
check() {
    v=$(nfs | tr '\n' ' ');  [ -z "$v" ]; line $? nfs "${v:-none mounted}"
    v=$(grep -v '^#' $F 2> /dev/null | grep -c '[[:space:]]nfs[[:space:]]'); [ "${v:-0}" -eq 0 ]; line $? fstab "${v:-0} NFS lines"
    ! mount | grep -q '^/dev/disk0s4 '; line $? disk0s4 "$(mount | grep '^/dev/disk0s4 ' || echo 'not mounted')"
    ! fusion; line $? Fusion "$(kextstat | grep -c com.vmware.kext) kexts loaded"
    v=$(ps -axo comm | grep -E 'vmware-vmx|VBoxHeadless|VirtualBoxVM|qemu-system' | grep -v grep); [ -z "$v" ]; line $? machines "${v:-none running}"
    pmset -g ps | grep -q 'AC Power'; line $? power "$(pmset -g ps | head -1)"
    [ "$(cat $OK 2> /dev/null)" = "$(sysctl -n hw.model)" ]; line $? lock "$OK $(cat $OK 2> /dev/null || echo missing)"
    [ -s $M/canary ] && [ -s $M/canary.sum ]; line $? canary "$(ls -l $M/canary 2> /dev/null | awk '{ print $5 }') bytes"
    ! kextstat | grep -q com.schmonz.hvf; line $? hvf "$(kextstat | grep -c com.schmonz.hvf) kexts of ours loaded"
    v=$(df -g / | awk 'NR == 2 { print $4 }'); [ "$v" -ge 10 ]; line $? space "$v GB free"
    v=$(who | grep console); [ -z "$v" ] || echo "note  someone is logged in at the console: $v"
}
case $2 in
check) check; exit $bad ;;
on)
    mkdir -p $M
    if [ ! -e $B ] && grep -v '^#' $F 2> /dev/null | grep -q '[[:space:]]nfs[[:space:]]'; then
        sudo -n cp -p $F $B && sudo -n sed -i '' '/^#/!s/^\(.*[[:space:]]nfs[[:space:]].*\)$/#hvf-metal# \1/' $F || exit 1
        echo "did: NFS lines in $F commented out; the original is $B"
        sudo -n automount -vc > /dev/null 2>&1
    fi
    for v in $(nfs); do sudo -n umount "$v" && echo "did: unmounted $v" || echo "in use: $v (someone has a file or a shell there)"; done
    if kextstat | grep -q com.schmonz.hvf; then sudo -n kextunload -b com.schmonz.hvf && echo "did: our own kext unloaded"; fi
    if fusion; then sudo -n "$SERVICES" --stop > $M/fusion.log 2>&1; touch $M/fusion.stopped; echo "did: Fusion's services stopped"; fi
    if [ ! -e $OK ]; then sysctl -n hw.model | sudo -n tee $OK > /dev/null; sudo -n chmod 644 $OK; echo "did: wrote $OK"; fi
    if [ ! -s $M/canary.sum ]; then
        # The sum is of what was written, not of what the disk gives back.
        head -c 2147483648 /dev/zero | openssl enc -aes-128-ofb -K 00000000000000000000000000000003 \
            -iv 00000000000000000000000000000000 | tee $M/canary | shasum -a 256 > $M/canary.new
        [ "$(ls -l $M/canary | awk '{ print $5 }')" = 2147483648 ] || { echo "the canary was not written"; exit 1; }
        mv $M/canary.new $M/canary.sum; echo "did: wrote $M/canary"
    fi
    check; exit $bad ;;
off)
    if kextstat | grep -q com.schmonz.hvf; then sudo -n kextunload -b com.schmonz.hvf && echo "undid: our kext unloaded"; fi
    if [ -e $B ]; then
        sudo -n mv $B $F && echo "undid: $F is the original again"
        sudo -n automount -vc > /dev/null 2>&1
    fi
    if [ -e $M/fusion.stopped ]; then sudo -n "$SERVICES" --start >> $M/fusion.log 2>&1; rm $M/fusion.stopped; echo "undid: Fusion's services started"; fi
    if [ -e $OK ]; then sudo -n rm $OK && echo "undid: removed $OK"; fi
    if [ -e $M/canary ]; then rm -f "${M:?}/canary" "${M:?}/canary.sum"; echo "undid: removed the canary"; fi
    [ ! -e $B ] && [ ! -e $OK ] || exit 1 ;;
esac
