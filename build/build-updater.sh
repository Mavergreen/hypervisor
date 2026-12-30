#!/bin/sh
# platform: host-agnostic
set -eu
cd "$(dirname "$0")/.."
. build/lib.sh
[ $# -eq 2 ] || { echo "usage: build-updater.sh VERSION OUTDIR" >&2; exit 2; }
sh "$SHIPYARD_SCRIPTS/build_updater.sh" --product hypervisor --display-name "Hypervisor for Mavericks" --version "$1" \
  --confirm-title "Hypervisor for Mavericks updated" \
  --confirm-body "The new hypervisor kext and framework are installed. Any running VM must be restarted to use them." \
  --pubkey updater/ed25519_key.pub --clang22-pin components/clang22 --arch x86_64 --generic-icon --out-dir "$2"
