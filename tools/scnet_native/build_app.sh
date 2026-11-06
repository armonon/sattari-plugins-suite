#!/bin/bash
set -euo pipefail

if [[ -z "${DEVELOPER_DIR:-}" && -d /Applications/Xcode.app/Contents/Developer ]]; then
    export DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer
fi

TASK_DIR="$(cd "$(dirname "$0")" && pwd)"
APP_PATH="$TASK_DIR/build/StemDeck Stem Lab.app"
MODEL_PATH=""

usage() {
    cat <<'HELP'
Build the native macOS StemDeck four-stem audition app.

Usage: ./build_app.sh [--model /path/to/scnet_coreml.mlmodelc] [--output /path/App.app]

--model embeds an already compiled model in the app for portable use.
Without it, choose a model in the app or launch its executable with --model PATH.
The app can also be launched with --audio PATH to preselect an audio file.
Use --stems DIRECTORY to audition four previously exported WAV files.
This script builds and signs locally; it does not run separation or download a model.

iPhone: see App/project.yml. Generate with xcodegen, open the project in Xcode,
select your signing team and run on a device. Put scnet_coreml.mlpackage in
plugins/stemdeck/native/Models before generating; Xcode compiles it for iOS. A model compiled
for macOS cannot be reused on the phone.
HELP
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --model) MODEL_PATH="$2"; shift 2 ;;
        --output) APP_PATH="$2"; shift 2 ;;
        --help|-h) usage; exit 0 ;;
        *) printf 'Unknown argument: %s\n' "$1" >&2; usage >&2; exit 2 ;;
    esac
done

if [[ "$(uname -m)" != arm64 ]]; then
    printf 'This prototype build targets Apple Silicon.\n' >&2
    exit 1
fi
if [[ -n "$MODEL_PATH" && ( ! -d "$MODEL_PATH" || "$MODEL_PATH" != *.mlmodelc ) ]]; then
    printf '%s\n' '--model must point to an existing compiled .mlmodelc directory.' >&2
    exit 2
fi

mkdir -p "$APP_PATH/Contents/MacOS" "$APP_PATH/Contents/Resources"
xcrun swiftc -O -swift-version 5 -parse-as-library \
    -target arm64-apple-macos14.0 \
    "$TASK_DIR"/../../plugins/stemdeck/native/Sources/*.swift \
    "$TASK_DIR/App/ProgressiveStemPlayback.swift" \
    "$TASK_DIR/App/StemDeckStemLab.swift" \
    -o "$APP_PATH/Contents/MacOS/StemDeckStemLab"

cat > "$APP_PATH/Contents/Info.plist" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>CFBundleIdentifier</key><string>audio.sattari.stemdeck.stemlab</string>
  <key>CFBundleName</key><string>StemDeck Stem Lab</string>
  <key>CFBundleDisplayName</key><string>StemDeck Stem Lab</string>
  <key>CFBundleExecutable</key><string>StemDeckStemLab</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleShortVersionString</key><string>0.1.0</string>
  <key>CFBundleVersion</key><string>1</string>
  <key>LSMinimumSystemVersion</key><string>14.0</string>
  <key>NSHighResolutionCapable</key><true/>
</dict></plist>
PLIST

if [[ -n "$MODEL_PATH" ]]; then
    # ditto handles the model's folder contents without shell glob expansion.
    ditto "$MODEL_PATH" "$APP_PATH/Contents/Resources/scnet_coreml.mlmodelc"
fi
if [[ -d "$TASK_DIR/../../plugins/stemdeck/native/Licenses" ]]; then
    ditto "$TASK_DIR/../../plugins/stemdeck/native/Licenses" "$APP_PATH/Contents/Resources/Licenses"
fi
/usr/bin/codesign --force --deep --sign - "$APP_PATH"
printf 'Built %s\n' "$APP_PATH"
