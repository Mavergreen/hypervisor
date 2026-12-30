#!/bin/sh
# platform: host-agnostic
# spec: HYPERVISOR.md -- Stage hypervisor.kext (Library/Extensions) and Hypervisor.framework
#   (Library/Frameworks) using shipyard's build-kext.sh.
# usage: tools/package.sh --version YYYYMMDD.N --clang22 PREFIX --cctools PREFIX [--sdk SDK] OUT
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
S=${SHIPYARD_SCRIPTS:-}
[ -n "$S" ] || die_msg="SHIPYARD_SCRIPTS is unset"
die() { echo "package: $*" >&2; exit 1; }
[ -n "$S" ] || die "$die_msg"
[ -f "$S/build-kext.sh" ] || die "$S/build-kext.sh not found"

VERSION=; CL=; CCT=; SDK=
while [ $# -gt 0 ]; do
  case "$1" in
    --version|--clang22|--cctools|--sdk)
      [ $# -ge 2 ] || die "$1 needs a value"
      case "$1" in
        --version) VERSION=$2 ;; --clang22) CL=$2 ;; --cctools) CCT=$2 ;; --sdk) SDK=$2 ;;
      esac
      shift 2 ;;
    -*) die "unknown option $1" ;;
    *) break ;;
  esac
done
[ -n "$VERSION" ] || die "--version is required"
[ -n "$CL" ] || die "--clang22 is required"
[ -n "$CCT" ] || die "--cctools is required"
[ $# -eq 1 ] && [ -n "$1" ] || die "OUT is required"
OUT=$1

STAGE="$OUT/kext-src"
TREE="$OUT/root"
rm -rf "$STAGE" "$TREE" "$OUT/kext-build"
mkdir -p "$STAGE" "$TREE/Library/Extensions" "$TREE/Library/Frameworks"

for f in "$ROOT"/kext/src/*; do
  case "${f##*/}" in
    hvf_vmx_mock.c) continue ;;
    *) cp "$f" "$STAGE/" ;;
  esac
done
cp "$ROOT/kext/Info.plist.in" "$STAGE/Info.plist.in"
sed -e 's/KMOD_EXPLICIT_DECL(com\.schmonz\.hvf, "0\.1\.0"/KMOD_EXPLICIT_DECL(dev.mavergreen.hypervisor, HVF_VERSION/' "$STAGE/hvf_info.c" > "$STAGE/hvf_info.c.new"
mv "$STAGE/hvf_info.c.new" "$STAGE/hvf_info.c"

set -- --name hypervisor --src "$STAGE" --include "$ROOT/common" \
  --version "$VERSION" --version-macro HVF_VERSION \
  --clang22 "$CL" --cctools "$CCT"
[ -z "$SDK" ] || set -- "$@" --sdk "$SDK"
sh "$S/build-kext.sh" "$@" "$OUT/kext-build" -- -DKERNEL_PRIVATE -DDRIVER_PRIVATE -DAPPLE -DNeXT -Wno-cast-function-type-mismatch

cp -R "$OUT/kext-build/hypervisor.kext" "$TREE/Library/Extensions/hypervisor.kext"

make -C "$ROOT/shim" clean
make -C "$ROOT/shim" INSTALL_NAME=/Library/Frameworks/Hypervisor.framework/Versions/A/Hypervisor
cp -R "$ROOT/shim/Hypervisor.framework" "$TREE/Library/Frameworks/Hypervisor.framework"

echo "staged: $TREE/Library/Extensions/hypervisor.kext"
echo "staged: $TREE/Library/Frameworks/Hypervisor.framework"
