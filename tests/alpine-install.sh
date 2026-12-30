#!/bin/sh
# platform: macOS-only -- drives 10.9 kext, QEMU, or bare-metal test host
# usage: tests/alpine-install.sh ACCEL [--record]   (on the host)
# spec: HYPERVISOR.md -- Installs Alpine from its ISO, unattended, onto an empty disk, boots the
#   result and compares its packages, by name and version, with
#   alpine/reference-install. The ISO has no kernel or boot loader, so packages
#   come from a copy of the needed part of Alpine's repository, served from the
#   system QEMU runs on. --record (tcg only) fills that copy from Alpine's
#   mirror and writes the reference and alpine/pins-install.
set -eu
cd "$(dirname "$0")/.."
D=${ALPINE_DIR:-$HOME/vm-scratch/hvf-alpine}
R=/private/var/tmp/hvf-alpine-install
ISO=alpine-virt-3.25.1-x86_64.iso
accel=${1:-} record=${2:-}
case $accel,$record in
tcg,|tcg,--record|hvf,) ;;
*) sed -n 2,9p "$0" >&2; exit 2 ;;
esac
fail() { echo "FAIL: $*"; exit 1; }
on() { tools/alpine.sh on $accel "$1"; }
mkdir -p "$D/repo"
[ -n "$record" ] || (cd "$D/repo" && shasum -s -a 256 -c -) < alpine/pins-install ||
    fail "$D/repo is not what alpine/pins-install says"
if [ $accel = tcg ]; then
    images=$D qemu=$PWD/build/qemu-pack shim=$PWD/shim www=$PWD/tools/www.py sudo= cpu=max
else
    images='$HOME/alpine' qemu='$HOME/qemu' shim='$HOME/hvf/shim' www='$HOME/hvf/tools/www.py' sudo="sudo -n" cpu=host
    if ! on "cd alpine/repo 2>/dev/null && shasum -s -a 256 -c -" < alpine/pins-install; then
        (cd "$D" && tar cf - repo $ISO) | on 'mkdir -p alpine && tar xf - -C alpine'
        on "cd alpine/repo && shasum -s -a 256 -c -" < alpine/pins-install || fail "the copy to the dev guest is damaged"
    fi
fi
[ "$(on "shasum -a 256 $images/$ISO" | cut -c1-64)" = "$(awk -v n=$ISO '$2 == n { print $1 }' alpine/pins)" ] || fail "the ISO is not the pinned one"
alive="$sudo kill -0 \$(cat $R/pid 2>/dev/null) 2>/dev/null"
if on "$alive"; then fail "an earlier install is still running [$accel]"; fi
stop() { on "$alive && $sudo kill \$(cat $R/pid); kill \$(cat $R/www.pid)" >/dev/null 2>&1 || true; }
trap stop EXIT; trap 'exit 1' INT TERM
if [ -n "$record" ]; then www="$PWD/tools/repo-fill.py" up=http://dl-cdn.alpinelinux.org/alpine; else up=; fi

on "$sudo rm -rf $R; mkdir $R; cd $images/repo && { nohup /usr/bin/python $www $R/port $up > $R/www.log 2>&1 < /dev/null & }
    echo \$! > $R/www.pid; n=0; until [ -s $R/port ] || [ \$n -ge 30 ]; do sleep 1; n=\$((n + 1)); done
    mkfifo $R/in; [ -s $R/port ]" || fail "the web server did not start"
port=$(on "cat $R/port")

# spec: HYPERVISOR.md -- boot NAME ARGS...: starts QEMU with its serial console in $R/NAME.
boot() {
    name=$1; shift
    on "cd $R; exec 3<>in
        $sudo nohup env DYLD_FRAMEWORK_PATH=$shim sh -c 'echo \$\$ > $R/pid.new; exec \"\$@\"' q \
        $qemu/qemu-system-x86_64 -L $qemu -accel $accel -machine pc -cpu $cpu -m 1024 -smp 1 \
        -display none -monitor none -serial stdio -no-reboot \
        -drive file=$R/disk.qcow2,if=virtio,format=qcow2 \
        -netdev user,id=n -device virtio-net-pci,netdev=n,romfile= $* < in > $R/$name 2> $R/err &
        until [ -s pid.new ]; do sleep 1; done; mv -f pid.new pid
        nohup sh -c 'while $alive; do sleep 1; done' <&3 > /dev/null 2>&1 &"
}
# spec: HYPERVISOR.md -- say NAME SECONDS PATTERN [TEXT]: waits for PATTERN on that console, then types TEXT.
say() {
    s=$(on "n=0; until LC_ALL=C grep -aEq '$3' $R/$1; do n=\$((n + 1))
        [ \$n -le $2 ] || { echo late; exit; }; $alive || { echo gone; exit; }; sleep 1; done; echo \$n")
    case $s in
    ''|*[!0-9]*) on "tail -c 2000 $R/$1; cat $R/err" || true; fail "no '$3' (${s:-no answer}) [$accel]" ;;
    esac
    [ -z "${4:-}" ] || on "cat > $R/in" <<END
$4
END
}
off() { on "n=0; while $alive; do n=\$((n + 1)); [ \$n -le 120 ] || exit 1; sleep 1; done" || fail "it did not power off [$accel]"; }

# spec: HYPERVISOR.md -- Not every machine under test has qemu-img; there, this comes with the set.
[ -s "$D/empty.qcow2" ] || /opt/pkg/bin/qemu-img create -q -f qcow2 "$D/empty.qcow2" 4G
on "cat > $R/disk.qcow2" < "$D/empty.qcow2"
t=$(date +%s)
boot live "-drive file=$images/$ISO,media=cdrom,readonly=on -boot d"
say live 600 'login:' root
# spec: HYPERVISOR.md -- The answers go in line by line, so nothing has to be fetched for them.
sed "s|^APKREPOSOPTS=.*|APKREPOSOPTS=http://10.0.2.2:$port/v3.25/main|" alpine/answers > "$D/answers.tmp"
say live 120 '~#' "cat > /tmp/a <<'EOA'
$(cat "$D/answers.tmp")
EOA
ERASE_DISKS=/dev/vda setup-alpine -e -f /tmp/a > /tmp/log 2>&1; echo SETUP-STATUS \$?
tail -5 /tmp/log | cut -c1-200; sed -i 's/^#ttyS0::/ttyS0::/' /mnt/etc/inittab 2>/dev/null; poweroff"
say live 3600 'SETUP-STATUS [0-9]'
on "LC_ALL=C grep -aq 'SETUP-STATUS 0' $R/live" || { on "tail -c 1500 $R/live"; fail "setup-alpine failed [$accel]"; }
off
echo "installed in $(($(date +%s) - t)) s [$accel]"
boot disk ""
say disk 600 'login:' root
say disk 120 '~#' 'apk info -v 2>/dev/null | sort | sed "s/^/PKG /"; echo PKG-END; poweroff'
say disk 120 '^PKG-END'
off
got=$(on "LC_ALL=C tr -d '\\r' < $R/disk" | sed -n 's/^PKG //p')
n=$(echo "$got" | grep -c . || true)
[ "$n" -gt 0 ] || fail "no packages listed [$accel]"
if [ -n "$record" ]; then
    echo "$got" > alpine/reference-install
    (cd "$D/repo" && find v3.25 -type f | sort | xargs shasum -a 256) > alpine/pins-install || exit 1
    echo "recorded $n packages and $(wc -l < alpine/pins-install | tr -d ' ') files"
elif [ "$got" = "$(cat alpine/reference-install)" ]; then
    echo "PASS: same $n packages [$accel]"
else
    echo "$got" | diff alpine/reference-install - || true
    fail "the installed packages differ [$accel]"
fi
