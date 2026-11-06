#!/bin/zsh
set -euo pipefail
root="$(cd "$(dirname "$0")" && pwd)"
export DEVELOPER_DIR="${DEVELOPER_DIR:-/Applications/Xcode.app/Contents/Developer}"
mkdir -p "$root/build"
xcrun swiftc -O -swift-version 5 -warnings-as-errors -parse-as-library -target arm64-apple-macos14.0 \
  "$root"/../../plugins/stemdeck/native/Sources/*.swift "$root/Tests/ProgressiveChecks.swift" \
  -framework Accelerate -framework CoreML -framework AVFoundation -o "$root/build/progressive-checks"
if [[ "${1:-}" == "--build-only" ]]; then
  print -r -- "$root/build/progressive-checks"
else
  "$root/build/progressive-checks" "$@"
fi
