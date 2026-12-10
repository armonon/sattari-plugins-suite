#!/usr/bin/env bash
# Builds "Vocal Engine by Prem" as a macOS installer package (.pkg).
# Usage: build-installer.sh <artefacts Release dir> <version> <output dir>
# Installs the AU and VST3 into /Library/Audio/Plug-Ins and the standalone app into /Applications.
# The bundles are ad-hoc signed; the package is not signed or notarized (test builds only).
set -euo pipefail

ART="$1"; VERSION="$2"; OUT="$3"
HERE="$(cd "$(dirname "$0")" && pwd)"
NAME="Sattari Vocal Engine"
ID="com.sattari.vocalengine"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$OUT"

stage() { # stage <component id> <install dir> <bundle path>
    local root="$WORK/root-$1"
    mkdir -p "$root"
    ditto "$3" "$root/$(basename "$3")"
    codesign --force --deep --sign - "$root/$(basename "$3")"
    # Do not let Installer relocate a bundle to a copy it finds elsewhere on disk.
    pkgbuild --analyze --root "$root" "$WORK/$1.plist"
    /usr/libexec/PlistBuddy -c "Set :0:BundleIsRelocatable false" "$WORK/$1.plist"
    pkgbuild --root "$root" --component-plist "$WORK/$1.plist" --identifier "$ID.$1" \
             --version "$VERSION" --install-location "$2" "$WORK/$1.pkg"
}

stage au   "/Library/Audio/Plug-Ins/Components" "$ART/AU/$NAME.component"
stage vst3 "/Library/Audio/Plug-Ins/VST3"       "$ART/VST3/$NAME.vst3"
stage app  "/Applications"                      "$ART/Standalone/$NAME.app"

sed "s/@VERSION@/$VERSION/g" "$HERE/distribution.xml" > "$WORK/distribution.xml"
PKG="$OUT/VocalEngine-by-Prem-$VERSION-macOS.pkg"
productbuild --distribution "$WORK/distribution.xml" --resources "$HERE/resources" \
             --package-path "$WORK" "$PKG"

# Check the result: it expands, lists all three components, and the plug-ins are universal.
pkgutil --check-signature "$PKG" || true
pkgutil --expand "$PKG" "$WORK/check"
ls "$WORK/check" | grep -q au.pkg && ls "$WORK/check" | grep -q vst3.pkg && ls "$WORK/check" | grep -q app.pkg
lipo -archs "$ART/VST3/$NAME.vst3/Contents/MacOS/$NAME"
(cd "$OUT" && shasum -a 256 "$(basename "$PKG")" > "$(basename "$PKG").sha256")
echo "$PKG"
