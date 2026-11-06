#!/bin/zsh
set -euo pipefail
root="$(cd "$(dirname "$0")" && pwd)"
destination="${1:-$root/build/stemlab}"
mkdir -p "$(dirname "$destination")"
export DEVELOPER_DIR="${DEVELOPER_DIR:-/Applications/Xcode.app/Contents/Developer}"
xcrun swiftc -O -swift-version 5 -target arm64-apple-macos14.0 \
  "$root"/../../plugins/stemdeck/native/Sources/*.swift "$root/CLI/main.swift" \
  -framework Accelerate -framework CoreML -framework AVFoundation -o "$destination"
print -r -- "$destination"
