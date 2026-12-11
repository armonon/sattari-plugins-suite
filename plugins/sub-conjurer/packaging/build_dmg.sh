#!/usr/bin/env bash
# Build a Developer-ID-signed, notarized DMG containing a user-level installer
# for the Sub Conjurer Audio Unit and VST3 plug-ins.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
PRODUCT="$ROOT/plugins/sub-conjurer"
VERSION="$(sed -n 's/^project(SUB_CONJURER_PLUGIN VERSION \([0-9.]*\).*/\1/p' "$PRODUCT/CMakeLists.txt")"
ART="${SUB_CONJURER_ARTIFACTS:-$ROOT/build/local/plugins/sub-conjurer/SubConjurer_artefacts}"
OUT="${SUB_CONJURER_RELEASE_OUT:-$ROOT/build/releases/sub-conjurer}"
DEV_APP="${DEV_APP:-$(security find-identity -v -p codesigning | sed -n 's/.*"\(Developer ID Application:[^"]*\)".*/\1/p' | head -1)}"
: "${DEV_APP:?no Developer ID Application identity is available}"
[ -n "${SKIP_NOTARIZE:-}" ] || : "${NOTARY_PROFILE:?set NOTARY_PROFILE to a notarytool keychain profile}"

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
step() { printf '\n==== %s\n' "$1"; }

notarize() {
  local log="$WORK/notary.json" submission status
  xcrun notarytool submit "$1" --keychain-profile "$NOTARY_PROFILE" --wait --output-format json >"$log"
  submission="$(plutil -extract id raw -o - "$log")"
  status="$(plutil -extract status raw -o - "$log")"
  echo "submission $submission: $status"
  if [ "$status" != Accepted ]; then
    xcrun notarytool log "$submission" --keychain-profile "$NOTARY_PROFILE"
    return 1
  fi
}

if [ -z "${SKIP_NOTARIZE:-}" ]; then
  xcrun notarytool history --keychain-profile "$NOTARY_PROFILE" >/dev/null
fi

AU="$ART/AU/Sub Conjurer.component"
VST3="$ART/VST3/Sub Conjurer.vst3"
[ -d "$AU" ] && [ -d "$VST3" ] || { echo "build the SubConjurer_AU and SubConjurer_VST3 targets first"; exit 2; }

# 0.1.1 was packaged from a tree with no build type, so the compiler did not
# optimise it and it could not keep up with real time. Refuse to do that again.
CACHE="$(cd "$ART" && while [ "$PWD" != / ] && [ ! -f CMakeCache.txt ]; do cd ..; done; echo "$PWD/CMakeCache.txt")"
grep -qE '^CMAKE_BUILD_TYPE:[A-Z]+=(Release|RelWithDebInfo)$' "$CACHE" || { echo "not a Release build: $CACHE"; exit 2; }

step "Sign universal plug-ins"
mkdir -p "$WORK/plugins" "$WORK/dmg" "$OUT"
ditto "$AU" "$WORK/plugins/Sub Conjurer.component"
ditto "$VST3" "$WORK/plugins/Sub Conjurer.vst3"
for bundle in "$WORK/plugins/Sub Conjurer.component" "$WORK/plugins/Sub Conjurer.vst3"; do
  lipo "$bundle/Contents/MacOS/Sub Conjurer" -verify_arch arm64 x86_64
  codesign --force --options runtime --timestamp --sign "$DEV_APP" "$bundle"
  codesign --verify --deep --strict "$bundle"
done

if [ -z "${SKIP_NOTARIZE:-}" ]; then
  step "Notarize and staple plug-ins"
  ditto -c -k "$WORK/plugins" "$WORK/plugins.zip"
  notarize "$WORK/plugins.zip"
  xcrun stapler staple "$WORK/plugins/Sub Conjurer.component"
  xcrun stapler staple "$WORK/plugins/Sub Conjurer.vst3"
fi

step "Build installer app"
APP="$WORK/dmg/Install Sub Conjurer.app"
sed "s/@VERSION@/$VERSION/g" "$PRODUCT/packaging/installer.applescript" >"$WORK/installer.applescript"
osacompile -o "$APP" "$WORK/installer.applescript"
PLIST="$APP/Contents/Info.plist"
plutil -replace CFBundleIdentifier -string com.Sattari.SubConjurerInstaller "$PLIST"
plutil -replace CFBundleShortVersionString -string "$VERSION" "$PLIST"
plutil -replace CFBundleVersion -string "$VERSION" "$PLIST"
plutil -replace LSMinimumSystemVersion -string 13.3 "$PLIST"
for key in $(plutil -convert json -o - "$PLIST" | grep -oE '"(NS[A-Za-z]+UsageDescription|LSMinimumSystemVersionByArchitecture)"' | tr -d '"'); do
  plutil -remove "$key" "$PLIST"
done
cp "$PRODUCT/packaging/install_payload.sh" "$APP/Contents/Resources/"
chmod +x "$APP/Contents/Resources/install_payload.sh"
ditto "$WORK/plugins" "$APP/Contents/Resources"
codesign --force --options runtime --timestamp --sign "$DEV_APP" "$APP"
codesign --verify --deep --strict "$APP"

step "Build disk image"
DMG="$OUT/Sub-Conjurer-$VERSION-macOS-universal.dmg"
rm -f "$DMG"
hdiutil create -volname "Sub Conjurer $VERSION" -srcfolder "$WORK/dmg" -fs HFS+ -format UDZO -ov "$DMG" >/dev/null
codesign --force --timestamp --sign "$DEV_APP" "$DMG"

if [ -z "${SKIP_NOTARIZE:-}" ]; then
  step "Notarize and staple disk image"
  notarize "$DMG"
  xcrun stapler staple "$DMG"
  xcrun stapler validate "$DMG"
  spctl --assess --type open --context context:primary-signature --verbose=2 "$DMG"
fi

echo "Done: $DMG"
shasum -a 256 "$DMG"
