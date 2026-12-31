#!/bin/sh
# platform: macOS-only -- drives 10.9 kext, QEMU, or bare-metal test host
# spec: HYPERVISOR.md -- usage: tools/qemu-guest.sh pack | push | run TIMEOUT ARGS...   (on the host)
#   pack  collects the QEMU built in Phase 0, the libraries it needs and the
#       firmware files into build/qemu-pack/, relinked to run from any directory.
#   push  copies that to ~/qemu in the hvfdev guest.
#   run   runs it there as root against this tree's Hypervisor.framework (the
#       guest's ~/hvf/shim; tools/guesttest.sh puts it there), with the real
#       kext loaded. Prints QEMU's stdout, then its stderr on stderr. Stops
#       QEMU after TIMEOUT seconds, or as soon as its output matches the
#       extended regular expression in $UNTIL. When the output first matches
#       $AFTER, types $SEND (no single quotes in it) and a newline.
set -eu
cd "$(dirname "$0")/.."
SRC=${QEMU_SRC:-/private/var/tmp/hvf-qemu-obj/emulators/qemu/work.ultimate-hat/qemu-11.1.4}
BIN=$SRC/build/qemu-system-x86_64
[ -x "$BIN" ] || BIN=$HOME/vm-scratch/hvf-qemu/qemu-system-x86_64
PACK=build/qemu-pack
FIRMWARE="bios-256k.bin kvmvapic.bin linuxboot_dma.bin vgabios-stdvga.bin efi-e1000.rom"

# spec: HYPERVISOR.md -- Libraries outside the system that a Mach-O file links, one per line.
deps() { otool -L "$1" | awk 'NR > 1 { print $1 }' | grep -v -e '^/usr/lib/' -e '^/System/' -e 'Hypervisor.framework' -e '^@' || true; }

case ${1:-} in
pack)
  [ -x "$BIN" ] || { echo "no QEMU binary; rebuild it as HYPERVISOR.md records" >&2; exit 1; }
  rm -rf "$PACK"; mkdir -p "$PACK/lib"
  cp "$BIN" "$PACK/qemu-system-x86_64"
  for f in $FIRMWARE; do cp "$SRC/pc-bios/$f" "$PACK/"; done
  todo=$(deps "$PACK/qemu-system-x86_64")
  while [ -n "$todo" ]; do
    next=
    for lib in $todo; do
      [ -e "$PACK/lib/$(basename "$lib")" ] && continue
      cp "$lib" "$PACK/lib/"; chmod u+w "$PACK/lib/$(basename "$lib")"
      next="$next $(deps "$lib")"
    done
    todo=$next
  done
  for f in "$PACK/qemu-system-x86_64" "$PACK"/lib/*; do
    case $f in */lib/*) install_name_tool -id "@executable_path/lib/$(basename "$f")" "$f" ;; esac
    for lib in $(deps "$f"); do
      install_name_tool -change "$lib" "@executable_path/lib/$(basename "$lib")" "$f"
    done
  done
  du -sh "$PACK" | awk '{ print "packed " $1 }'
  ;;
push)
  [ -d "$PACK" ] || { echo "run pack first" >&2; exit 1; }
  tar cf - -C "$PACK" . | tools/on.sh 'rm -rf qemu && mkdir qemu && tar xf - -C qemu'
  ;;
run)
  t=$2; shift 2
  args=
  for a in "$@"; do args="$args '$(printf %s "$a" | sed "s/'/'\\\\''/g")'"; done
  tools/on.sh "
    kextstat | grep -q dev.mavergreen.hypervisor || (cd ~/hvf && make load HVF_VMX_IMPL=real >/dev/null 2>&1)
    cd ~/qemu && rm -f out err in && mkfifo in && exec 3<>in
    sudo env DYLD_FRAMEWORK_PATH=\$HOME/hvf/shim sh -c 'echo \$\$ > pid; exec ./qemu-system-x86_64 -L . \"\$@\" < in > out 2> err' qemu $args &
    n=0; sent=; how='timed out'
    while [ \$n -lt $t ]; do
      sleep 1; n=\$((n + 1))
      sudo kill -0 \$(cat pid) 2>/dev/null || { how=exited; break; }
      if [ -z \"\$sent\" ] && [ -n '${AFTER:-}' ] && grep -E -q '${AFTER:-}' out; then
        printf '%s\n' '${SEND:-}' >&3; sent=1
      fi
      [ -n '${UNTIL:-}' ] && grep -E -q '${UNTIL:-}' out && { how='matched'; break; }
    done
    sudo kill \$(cat pid) 2>/dev/null; wait
    cat out; cat err >&2; echo >&2; echo \"qemu-guest: \$how after \$n s\" >&2" 2>&1 | grep -v -e 'WARNING: connection is not' -e 'store now, decrypt later' -e 'pq.html' || true
  ;;
*)
  sed -n 2,13p "$0" >&2; exit 2 ;;
esac
