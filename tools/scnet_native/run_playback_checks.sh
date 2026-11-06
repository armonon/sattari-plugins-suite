#!/bin/zsh
set -euo pipefail
root="$(cd "$(dirname "$0")" && pwd)"
export DEVELOPER_DIR="${DEVELOPER_DIR:-/Applications/Xcode.app/Contents/Developer}"
mkdir -p "$root/build"
xcrun swiftc -O -D STEMLAB_TESTING -swift-version 5 -warnings-as-errors -parse-as-library -target arm64-apple-macos14.0 \
  "$root"/../../plugins/stemdeck/native/Sources/*.swift "$root/App/ProgressiveStemPlayback.swift" "$root/Tests/ProgressivePlaybackChecks.swift" \
  -framework Accelerate -framework CoreML -framework AVFoundation -framework AppKit -o "$root/build/playback-checks"
if [[ "${1:-}" == "--build-only" ]]; then
  print -r -- "$root/build/playback-checks"
else
  "$root/build/playback-checks"
fi
