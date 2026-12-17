#!/bin/bash
# Build the phone app for the iOS Simulator WITHOUT xcodebuild.
#
#   plugins/stemdeck/mobile/build-simulator.sh [build dir]
#
# xcodebuild refuses to build when the iOS platform it wants is not installed, even
# for a simulator whose runtime IS installed. Clang, swiftc and coremlcompiler only
# need the SDK inside Xcode.app, so this uses Ninja instead. It downloads, installs
# and signs nothing. Install the result with
#   xcrun simctl install <device> <app>
# The launch screen is declared in Info.plist here, because there is no ibtool step
# and without one iOS letterboxes the app. There is no app icon (that needs actool).
set -euo pipefail
repo="$(cd "$(dirname "$0")/../../.." && pwd)"
build="${1:-$repo/build/phone-simulator}"
export DEVELOPER_DIR="${DEVELOPER_DIR:-/Applications/Xcode.app/Contents/Developer}"
launcher=()
if command -v ccache >/dev/null; then
  for l in C CXX OBJC OBJCXX; do launcher+=("-DCMAKE_${l}_COMPILER_LAUNCHER=ccache"); done
fi
if [ ! -f "$build/build.ninja" ]; then
  cmake -S "$repo/plugins/stemdeck/mobile" -B "$build" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT=iphonesimulator \
    -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=17.0 \
    -DCMAKE_Swift_COMPILER_TARGET=arm64-apple-ios17.0-simulator \
    -DSTEMDECK_MOBILE_COREML="${STEMDECK_IOS_COREML:-ON}" \
    -DSTEMDECK_MOBILE_NATIVE_QA="${STEMDECK_IOS_NATIVE_QA:-OFF}" ${launcher[@]+"${launcher[@]}"}
fi
cmake --build "$build" --target StemDeckNativeMobile_Standalone -- -j"${JOBS:-3}"
app="$(find "$build" -maxdepth 6 -name 'Sattari Songboard.app' -type d | head -1)"
[ -n "$app" ] || { echo "no app was built"; exit 1; }
plist="$app/Info.plist"
pb=/usr/libexec/PlistBuddy
"$pb" -c 'Delete :UILaunchStoryboardName' "$plist" 2>/dev/null || true
"$pb" -c 'Add :UILaunchScreen dict' "$plist" 2>/dev/null || true
"$pb" -c 'Add :MinimumOSVersion string 17.0' "$plist" 2>/dev/null || true
"$pb" -c 'Add :CFBundleSupportedPlatforms array' -c 'Add :CFBundleSupportedPlatforms:0 string iPhoneSimulator' "$plist" 2>/dev/null || true
"$pb" -c 'Add :DTPlatformName string iphonesimulator' "$plist" 2>/dev/null || true
echo "APP $app"
