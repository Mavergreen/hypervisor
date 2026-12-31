#!/bin/sh
# platform: macOS-only -- drives 10.9 kext, QEMU, or bare-metal test host
# spec: HYPERVISOR.md -- usage (on the host; ACCEL is tcg or hvf):
#   tools/alpine.sh push            copy the image set to the dev guest's ~/alpine
#   tools/alpine.sh up ACCEL        boot it; returns when ssh answers; status 3:
#                                   refused, something else is running there
#   tools/alpine.sh reboot ACCEL    reboot it, keeping what it wrote
#   tools/alpine.sh ssh ACCEL CMD   run a command in it as root
#   tools/alpine.sh send ACCEL SRC CMD   the same, fed by the output of SRC,
#                                   run on the system QEMU runs on
#   tools/alpine.sh down ACCEL      power it off cleanly
#   tools/alpine.sh kill ACCEL      stop its QEMU at once
#   tools/alpine.sh on ACCEL CMD    run a command on the system QEMU runs on
#   tcg runs on this machine, hvf in the hvfdev guest with the real kext. Writes
#   go to a throwaway overlay that lasts until QEMU stops. The guest's sshd is
#   port 2222 on the loopback of the system QEMU runs on; the serial console is
#   in /private/var/tmp/hvf-alpine-run/console there.
#   ALPINE_ARGS adds QEMU arguments. HVF_TARGET: see tools/on.sh.
#   ALPINE_KARGS, if set, even to nothing: boot the image's own kernel directly,
#   with the image's arguments less tsc_early_khz (that is one machine's TSC),
#   plus these; -NAME takes NAME out. The image is not changed.
set -eu
cd "$(dirname "$0")/.."
D=${ALPINE_DIR:-$HOME/vm-scratch/hvf-alpine}
R=/private/var/tmp/hvf-alpine-run
quiet() { grep -v '^\*\* ' >&2 || true; }      # ssh's remarks on an old server
die() { echo "alpine: $*" >&2; exit 1; }

cmd=${1:-} accel=${2:-}
case $cmd in
push) accel=hvf ;;
up|reboot|ssh|send|down|kill|on)
    case $accel in tcg|hvf) shift 2 ;; *) die "ACCEL must be tcg or hvf" ;; esac ;;
*) sed -n 2,21p "$0" >&2; exit 2 ;;
esac

if [ "$accel" = tcg ]; then
    on() { sh -c "$1"; }
    sudo= cpu=max images=$D qemu=$PWD/build/qemu-pack shim=$PWD/shim
    ssh=ssh
else
    on() { tools/on.sh "$1" 2>/dev/null; }
    sudo="sudo -n" cpu=host images='$HOME/alpine' qemu='$HOME/qemu' shim='$HOME/hvf/shim'
    # spec: HYPERVISOR.md -- 10.9's own ssh (6.2p2) offers only keys that a current sshd refuses, so
    #   push also takes this machine's, which needs nothing but 10.9's libraries.
    ssh='$HOME/alpine/ssh'
fi
alive="$sudo kill -0 \$(cat $R/pid0 2>/dev/null) 2>/dev/null"      # false when there is no pid0
# spec: HYPERVISOR.md -- Runs $* in the guest, from the system QEMU runs on. Its stderr comes on stdout.
#   With again=3 a connection that dies within a second is made again, up to
#   three times: of two made at the same moment, QEMU's port forwarding here
#   drops one (measured: 8 of 8 rounds, under tcg and without the kext too). What
#   ssh itself has to say goes to $R/ssh.log, apart from the output.
again=0
guest() {
    on "n=0; while :; do t=\$(date +%s)
        ${feed:-} $ssh -E $R/ssh.log -i $images/id_ed25519 -p 2222 -o IdentitiesOnly=yes -o UserKnownHostsFile=/dev/null \
        -o StrictHostKeyChecking=no -o LogLevel=ERROR -o BatchMode=yes -o ConnectTimeout=100 \
        -o ServerAliveInterval=30 -o ServerAliveCountMax=4 root@127.0.0.1 \
        '$(printf %s "$*" | sed "s/'/'\\\\''/g")' 2>&1
        rc=\$?; n=\$((n + 1))
        [ \$rc -eq 255 ] && [ \$n -le $again ] && [ \$((\$(date +%s) - t)) -le 1 ] || exit \$rc
        sleep 0.\$((n * 3)); done"
}
# spec: HYPERVISOR.md -- Waits for login prompt number $1, then for ssh. Ceilings: 10 and 2 minutes.
await_up() {
    s=$(on "n=0; while [ \$(grep -ac 'login:' $R/console) -lt $1 ]; do
            n=\$((n + 1)); [ \$n -le 600 ] || { echo late; exit; }
            $alive || { echo gone; exit; }
            ! grep -aq 'Kernel panic' $R/console || { echo panic; exit; }
            sleep 1; done; echo \$n")
    case $s in
    ''|*[!0-9]*) on "tail -30 $R/console; cat $R/err" >&2 || true
        die "no login prompt (${s:-no answer}) [$accel]" ;;
    esac
    t=$(date +%s)
    until guest true >/dev/null 2>&1 < /dev/null; do
        [ $(($(date +%s) - t)) -lt 120 ] || die "no ssh 120 s after the login prompt [$accel]"
        sleep 1
    done
    echo "up: login prompt after $s s, ssh $(($(date +%s) - t)) s later [$accel]"
}

case $cmd in
push)       # only what is missing or different there
    ssh=$(command -v ssh)
    { cat "$D/SHA256SUMS"; (cd "$D" && shasum -a 256 id_ed25519) || exit 1; (cd "${ssh%/*}" && shasum -a 256 ssh) || exit 1; } |
        tools/on.sh 'mkdir -p alpine && cat > alpine/SHA256SUMS' 2>/dev/null
    for f in $(on 'cd alpine && shasum -a 256 -c SHA256SUMS 2>/dev/null' | sed -n 's/: FAILED.*//p'); do
        on "rm -f alpine/$f"
        case $f in ssh) from=$ssh ;; *) from=$D/$f ;; esac
        tools/on.sh "umask 077; cat > alpine/$f; case $f in ssh) chmod 700 alpine/ssh ;; esac" < "$from" 2>&1 | quiet
    done
    on 'cd alpine && shasum -a 256 -c SHA256SUMS'
    ;;
up)
    direct=
    if [ -n "${ALPINE_KARGS+set}" ]; then
        k=$(on "cat $images/cmdline") || die "no cmdline beside the image; tools/alpine-kernel.sh makes it"
        drop=" tsc_early_khz " more=
        for w in $ALPINE_KARGS; do case $w in -*) drop="$drop${w#-} " ;; *) more="$more $w" ;; esac; done
        keep=
        for w in $k; do case $drop in *" ${w%%=*} "*) ;; *) keep="$keep $w" ;; esac; done
        direct="-kernel $images/vmlinuz-virt -initrd $images/initramfs-virt -append '${keep# }$more'"
    fi
    if on "$alive"; then echo "alpine: a QEMU from an earlier up is running, pid $(on "cat $R/pid0") [$accel]" >&2; exit 3; fi
    if on 'nc -z 127.0.0.1 2222 >/dev/null 2>&1'; then echo "alpine: port 2222 is taken [$accel]" >&2; exit 3; fi
    [ $accel = tcg ] || on 'kextstat | grep -q dev.mavergreen.hypervisor ||
        (cd ~/hvf && make load HVF_VMX_IMPL=real >/dev/null 2>&1)' || die "the kext does not load"
    on "$sudo rm -rf $R; mkdir $R; cd $R
        $sudo nohup env DYLD_FRAMEWORK_PATH=$shim $qemu/qemu-system-x86_64 -L $qemu -pidfile $R/pid \
        -accel $accel -machine pc -cpu $cpu -m 512 -smp 1 -display none -monitor none \
        -serial file:$R/console \
        -drive file=$images/root.qcow2,if=virtio,format=qcow2,snapshot=on \
        -drive file=$images/data.img,if=virtio,format=raw,readonly=on \
        -netdev user,id=n,hostfwd=tcp:127.0.0.1:2222-:22 -device virtio-net-pci,netdev=n,romfile= \
        $direct ${ALPINE_ARGS:-} > $R/out 2> $R/err < /dev/null &
        n=0; until [ -s $R/pid ] || [ \$n -ge 20 ]; do sleep 1; n=\$((n + 1)); done
        $sudo cat $R/pid > $R/pid0"      # QEMU removes its own pid file before it has ended
    on "$alive" || { on "cat $R/err" >&2 || true; die "QEMU did not start [$accel]"; }
    await_up 1
    ;;
reboot)
    n=$(on "grep -ac 'login:' $R/console")
    guest reboot || true
    await_up $((n + 1))
    ;;
ssh) again=3; guest "$@" ;;
send) from=$1; shift; feed="$from |" again=3; guest "$@" ;;
on) on "$1" ;;
down)
    on "$alive" || die "no QEMU is running [$accel]"
    guest poweroff || true
    on "n=0; while $alive; do n=\$((n + 1)); [ \$n -le 60 ] || exit 1; sleep 1; done" ||
        { on "$sudo kill \$(cat $R/pid0)" || true; die "still running 60 s after poweroff; killed [$accel]"; }
    on "grep -aq 'reboot: Power down' $R/console" || die "QEMU ended without a clean power-off [$accel]"
    ;;
kill)
    on "if $alive; then $sudo kill \$(cat $R/pid0); while $alive; do sleep 1; done; fi"
    ;;
esac
