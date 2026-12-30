#!/bin/sh
# platform: host-agnostic
#   usage: UPD_APP=<hypervisor-updater.app> VERSION=<version> sh build/package-pkg.sh
set -eu
MAVERICKS_ROOT="$(cd "$(dirname "$0")/.." && pwd)"; export MAVERICKS_ROOT
. "$MAVERICKS_ROOT/build/lib.sh"
: "${UPD_APP:?package-pkg: UPD_APP (built updater .app) required}"
: "${VERSION:?package-pkg: VERSION (full version) required}"
[ -x "$UPD_APP/Contents/MacOS/hypervisor-updater" ] \
  || { echo "package-pkg: $UPD_APP has no executable Contents/MacOS/hypervisor-updater" >&2; exit 1; }
OUT="${OUT:-$(hypervisor_build_dir)/out}"
ID=dev.mavergreen.hypervisor
STAGE="$OUT/pkg-root"
SCR="$OUT/pkg-scripts"
KEXT_SRC="$OUT/kext-src"
KEXT_OUT="$OUT/kext"
mkdir -p "$OUT"
rm -rf "${STAGE:?}" "${SCR:?}" "${KEXT_SRC:?}" "${KEXT_OUT:?}" "$OUT/component"
rm -f "$OUT"/hypervisor-*.pkg "$OUT"/build-info-*.txt

hypervisor_tools
cctools="$(sh "$SHIPYARD_SCRIPTS/fetch_cctools.sh" "$MAVERICKS_ROOT/components/cctools" "$OUT/tools/cctools")"
SDK="$(sh "$SHIPYARD_SCRIPTS/fetch_sdk.sh")"

mkdir -p "$KEXT_SRC"
for f in "$MAVERICKS_ROOT"/kext/src/*; do
  case "${f##*/}" in
    hvf_vmx_mock.c) continue ;;
    *) cp "$f" "$KEXT_SRC/" ;;
  esac
done
cp "$MAVERICKS_ROOT/kext/Info.plist.in" "$KEXT_SRC/Info.plist.in"
sed -e 's/KMOD_EXPLICIT_DECL(com\.schmonz\.hvf, "0\.1\.0"/KMOD_EXPLICIT_DECL(dev.mavergreen.hypervisor, HVF_VERSION/' \
  "$KEXT_SRC/hvf_info.c" > "$KEXT_SRC/hvf_info.c.new"
mv "$KEXT_SRC/hvf_info.c.new" "$KEXT_SRC/hvf_info.c"

sh "$SHIPYARD_SCRIPTS/build-kext.sh" --name hypervisor --src "$KEXT_SRC" \
  --include "$MAVERICKS_ROOT/common" --version "$VERSION" --version-macro HVF_VERSION \
  --clang22 "$CL" --cctools "$cctools" --sdk "$SDK" "$KEXT_OUT" \
  -- -DKERNEL_PRIVATE -DDRIVER_PRIVATE -DAPPLE -DNeXT >&2

K="$STAGE/Library/Extensions/hypervisor.kext"
F="$STAGE/Library/Frameworks/Hypervisor.framework"
mkdir -p "$STAGE/Library/Extensions" "$F/Versions/A/Headers" "$F/Versions/A/Resources"
cp -R "$KEXT_OUT/hypervisor.kext" "$K"
# platform: kextd refuses a kext writable by anyone but root (kext_tools 10.9, checkFileOwnership)
find "$K" -type d -exec chmod 755 {} +
find "$K" -type f -exec chmod 644 {} +
chmod 755 "$K/Contents/MacOS/hypervisor"

cp "$MAVERICKS_ROOT"/shim/include/Hypervisor/*.h "$F/Versions/A/Headers/"
cat > "$F/Versions/A/Resources/Info.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN"
  "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleDevelopmentRegion</key><string>English</string>
  <key>CFBundleExecutable</key><string>Hypervisor</string>
  <key>CFBundleIdentifier</key><string>$ID.framework</string>
  <key>CFBundleInfoDictionaryVersion</key><string>6.0</string>
  <key>CFBundleName</key><string>Hypervisor</string>
  <key>CFBundlePackageType</key><string>FMWK</string>
  <key>CFBundleShortVersionString</key><string>$VERSION</string>
  <key>CFBundleVersion</key><string>$VERSION</string>
</dict>
</plist>
EOF
"$CL/bin/clang" --no-default-config --target=x86_64-apple-macos10.9 -mmacosx-version-min=10.9 \
  -isysroot "$SDK" -Wall -Wextra -std=c99 -O2 -I"$MAVERICKS_ROOT/shim/include" -I"$MAVERICKS_ROOT/common" \
  -dynamiclib -install_name /Library/Frameworks/Hypervisor.framework/Versions/A/Hypervisor \
  -compatibility_version 1 -current_version 1 -framework IOKit \
  -o "$F/Versions/A/Hypervisor" "$MAVERICKS_ROOT/shim/src/hv.c" >&2
ln -sfn A "$F/Versions/Current"
ln -sfn Versions/Current/Headers "$F/Headers"
ln -sfn Versions/Current/Resources "$F/Resources"
ln -sfn Versions/Current/Hypervisor "$F/Hypervisor"

sh "$SHIPYARD_SCRIPTS/stage_product.sh" --stage "$STAGE" --product hypervisor \
  --name "Hypervisor for Mavericks" --version "$VERSION" --updater-app "$UPD_APP" \
  --scripts-out "$SCR" --boot-kext $ID >&2
mkdir "$OUT/component"
sh "$SHIPYARD_SCRIPTS/build_component_pkg.sh" --root "$STAGE" --identifier $ID --version "$VERSION" --scripts "$SCR" \
  --install-location / --out "$OUT/component/hypervisor-component.pkg" >&2
final="$OUT/hypervisor-$VERSION.pkg"
sh "$SHIPYARD_SCRIPTS/set_install_floor.sh" --identifier $ID --title "Hypervisor for Mavericks $VERSION" \
  --component "$OUT/component/hypervisor-component.pkg" --out "$final" --host-arch x86_64 --require-scripts >&2

pin() { tr -d ' \t\n' < "$MAVERICKS_ROOT/components/$1/version"; }
sh "$SHIPYARD_SCRIPTS/build-info.sh" "$OUT/build-info-release.txt" variant=release arch=x86_64 \
  prefix=/usr/local/mavergreen/hypervisor pkg="hypervisor-$VERSION.pkg" identifier=$ID \
  clang22="$(pin clang22)" cctools="$(pin cctools)"
printf '%s\n' "$final"
