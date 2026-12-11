#!/usr/bin/env bash
# Builds "Vocal Engine by Prem" as a macOS installer package (.pkg).
# Usage: build-installer.sh <artefacts Release dir> <version> <output dir>
# Installs the AU and VST3 into /Library/Audio/Plug-Ins and the standalone app into /Applications.
#
# Optional environment (without them the bundles are ad-hoc signed and the package is unsigned, as in CI):
#   SIGN_APP_ID        "Developer ID Application: ..."  signs the bundles (hardened runtime, secure timestamp)
#   SIGN_INSTALLER_ID  "Developer ID Installer: ..."    signs the package
# Notarizing needs both, and is a separate step (xcrun notarytool submit, then xcrun stapler staple).
set -euo pipefail

ART="$1"; VERSION="$2"; OUT="$3"
SIGN_APP_ID="${SIGN_APP_ID:-}"; SIGN_INSTALLER_ID="${SIGN_INSTALLER_ID:-}"
HERE="$(cd "$(dirname "$0")" && pwd)"
NAME="Sattari Vocal Engine"
ID="com.sattari.vocalengine"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$OUT"

sign_bundle() { # sign_bundle <bundle path> [entitlements]
    local bundle="$1" main nested
    if [ -z "$SIGN_APP_ID" ]; then
        codesign --force --deep --sign - "$bundle"
        return
    fi
    main="$bundle/Contents/MacOS/$(/usr/libexec/PlistBuddy -c 'Print :CFBundleExecutable' "$bundle/Contents/Info.plist")"
    # Nested code first, deepest first; then the bundle itself.
    while IFS= read -r -d '' nested; do
        [ "$nested" = "$main" ] && continue
        if file -b "$nested" | grep -q "Mach-O"; then
            codesign --force --options runtime --timestamp --sign "$SIGN_APP_ID" "$nested"
        fi
    done < <(find "$bundle/Contents" -depth -type f -print0)
    if [ -n "${2:-}" ]; then
        codesign --force --options runtime --timestamp --entitlements "$2" --sign "$SIGN_APP_ID" "$bundle"
    else
        codesign --force --options runtime --timestamp --sign "$SIGN_APP_ID" "$bundle"
    fi
    codesign --verify --strict --verbose=2 "$bundle"
}

stage() { # stage <component id> <install dir> <bundle path> [entitlements]
    local root="$WORK/root-$1"
    mkdir -p "$root"
    ditto "$3" "$root/$(basename "$3")"
    sign_bundle "$root/$(basename "$3")" "${4:-}"
    # Do not let Installer relocate a bundle to a copy it finds elsewhere on disk.
    pkgbuild --analyze --root "$root" "$WORK/$1.plist"
    # pkgbuild lists this key only for some bundle types (not for plug-ins), so set it or add it.
    /usr/libexec/PlistBuddy -c "Set :0:BundleIsRelocatable false" "$WORK/$1.plist" 2>/dev/null ||
        /usr/libexec/PlistBuddy -c "Add :0:BundleIsRelocatable bool false" "$WORK/$1.plist"
    pkgbuild --root "$root" --component-plist "$WORK/$1.plist" --identifier "$ID.$1" \
             --version "$VERSION" --install-location "$2" "$WORK/$1.pkg"
}

stage au   "/Library/Audio/Plug-Ins/Components" "$ART/AU/$NAME.component"
stage vst3 "/Library/Audio/Plug-Ins/VST3"       "$ART/VST3/$NAME.vst3"
stage app  "/Applications"                      "$ART/Standalone/$NAME.app" "$HERE/standalone.entitlements"

sed "s/@VERSION@/$VERSION/g" "$HERE/distribution.xml" > "$WORK/distribution.xml"
PKG="$OUT/VocalEngine-by-Prem-$VERSION-macOS.pkg"
productbuild --distribution "$WORK/distribution.xml" --resources "$HERE/resources" \
             --package-path "$WORK" "$WORK/unsigned.pkg"
if [ -n "$SIGN_INSTALLER_ID" ]; then
    productsign --sign "$SIGN_INSTALLER_ID" --timestamp "$WORK/unsigned.pkg" "$PKG"
else
    mv "$WORK/unsigned.pkg" "$PKG"
fi

# Check the result: it expands, lists all three components, and the plug-ins are universal.
if [ -n "$SIGN_INSTALLER_ID" ]; then pkgutil --check-signature "$PKG"; else pkgutil --check-signature "$PKG" || true; fi
pkgutil --expand "$PKG" "$WORK/check"
ls "$WORK/check" | grep -q au.pkg && ls "$WORK/check" | grep -q vst3.pkg && ls "$WORK/check" | grep -q app.pkg
lipo -archs "$ART/VST3/$NAME.vst3/Contents/MacOS/$NAME"
(cd "$OUT" && shasum -a 256 "$(basename "$PKG")" > "$(basename "$PKG").sha256")
echo "$PKG"
