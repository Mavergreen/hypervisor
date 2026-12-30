#!/bin/sh
# platform: macOS-only -- drives 10.9 kext, QEMU, or bare-metal test host
# usage: tools/alpine-image.sh [--force]   (on the host; build with big-job --cpus 1)
# spec: HYPERVISOR.md -- Builds the test system, an installed Alpine Linux, under QEMU's software
#   emulation in $ALPINE_DIR (default ~/vm-scratch/hvf-alpine):
#   root.qcow2 data.img big.bin   the disks and the file to fetch
#   vmlinuz-virt initramfs-virt cmdline   the root disk's own, for ALPINE_KARGS
#   SHA256SUMS packages           their hashes; the exact packages installed
#   id_ed25519                    logs in as root
#   Does nothing if they are there, intact and made from these same inputs.
set -eu
cd "$(dirname "$0")/.."
top=$PWD
D=${ALPINE_DIR:-$HOME/vm-scratch/hvf-alpine}
mkdir -p "$D"
inputs=$(cat alpine/pins alpine/answers alpine/live.sh alpine/work/*.sh tools/alpine-image.sh tools/alpine-kernel.sh tools/www.py | shasum -a 256 | cut -c1-64)
if [ "${1:-}" != --force ] && [ "$(cat "$D/inputs" 2>/dev/null)" = "$inputs" ] &&
    (cd "$D" && shasum -s -a 256 -c SHA256SUMS) 2>/dev/null; then
    echo "up to date"; exit 0
fi

grep -v '^#' alpine/pins | while read -r sum name from; do
    if [ ! -e "$D/$name" ]; then
        case $from in
        gen:*) key=${from#gen:}
            head -c "${key#*:}" /dev/zero | openssl enc -aes-128-ctr -K "${key%:*}" \
                -iv 00000000000000000000000000000000 > "$D/$name.part" ;;
        *) curl -fsSL -o "$D/$name.part" "$from" ;;
        esac
        mv "$D/$name.part" "$D/$name"
    fi
    [ "$(shasum -a 256 "$D/$name" | cut -c1-64)" = "$sum" ] ||
        { echo "alpine-image: $D/$name is not the pinned file" >&2; exit 1; }
done || exit 1     # 10.9's sh does not apply set -e to this pipeline
[ -e "$D/id_ed25519" ] || ssh-keygen -q -t ed25519 -N '' -C hvf-alpine -f "$D/id_ed25519"

W=$(mktemp -d /private/var/tmp/alpine-image.XXXXXX)
qemu= web=
trap 'kill $qemu $web 2>/dev/null || true; rm -rf "$W"' EXIT
trap 'exit 1' INT TERM
mkdir "$W/www"
cp -R alpine/answers alpine/live.sh alpine/work "$D/id_ed25519.pub" "$W/www/"
ln -s "$D/big.bin" "$W/www/big.bin"
ln -s "$D"/lua-*.tar.gz "$W/www/lua.tar.gz"
(cd "$W/www" && exec /usr/bin/python "$top/tools/www.py" "$W/port") > "$W/web.log" 2>&1 & web=$!
while [ ! -s "$W/port" ]; do
    sleep 1; kill -0 $web 2>/dev/null || { cat "$W/web.log" >&2; exit 1; }
done
url=http://10.0.2.2:$(cat "$W/port")

/opt/pkg/bin/qemu-img create -q -f qcow2 "$W/root.qcow2" 4G
mkfifo "$W/in"; exec 3<>"$W/in"
DYLD_FRAMEWORK_PATH=$top/shim build/qemu-pack/qemu-system-x86_64 -L build/qemu-pack \
    -accel tcg -machine pc -cpu max -m 1024 -smp 1 -display none -monitor none -serial stdio -no-reboot \
    -drive file="$W/root.qcow2",if=virtio,format=qcow2 \
    -drive file="$D/alpine-virt-3.25.1-x86_64.iso",media=cdrom,readonly=on -boot d \
    -netdev user,id=n -device virtio-net-pci,netdev=n,romfile= < "$W/in" > "$W/out" 2> "$W/err" & qemu=$!
# spec: HYPERVISOR.md -- waits up to $1 seconds for $2 in the output
await() {
    n=0
    until grep -aEq "$2" "$W/out"; do
        n=$((n + 1))
        if [ $n -gt "$1" ] || ! kill -0 $qemu 2>/dev/null; then
            tail -30 "$W/out"; cat "$W/err"
            echo "alpine-image: no '$2' after $n s" >&2; exit 1
        fi
        sleep 1
    done
}
await 300 'login:'
echo root >&3
await 60 '~#'
echo "ip link set eth0 up; udhcpc -q -i eth0; wget -q -O /tmp/live.sh $url/live.sh; sh /tmp/live.sh $url" >&3
await 1800 'IMAGE-(READY|FAILED)'
n=0; while kill -0 $qemu 2>/dev/null && [ $n -lt 120 ]; do sleep 1; n=$((n + 1)); done
if ! grep -aq '^IMAGE-READY' "$W/out" || kill -0 $qemu 2>/dev/null; then
    tail -40 "$W/out"; echo "alpine-image: the install failed" >&2; exit 1
fi
rm -f "$D/inputs"
tr -d '\r' < "$W/out" | sed -n 's/^PKG //p' > "$D/packages"
/opt/pkg/bin/qemu-img convert -O qcow2 "$W/root.qcow2" "$D/root.qcow2.part"
chmod 444 "$D/root.qcow2.part" "$D/data.img" "$D/big.bin"
mv -f "$D/root.qcow2.part" "$D/root.qcow2"
tools/alpine-kernel.sh tcg      # writes SHA256SUMS too
echo "$inputs" > "$D/inputs"
echo "built: root.qcow2 $(du -m "$D/root.qcow2" | cut -f1) MB, $(wc -l < "$D/packages" | tr -d ' ') packages"
