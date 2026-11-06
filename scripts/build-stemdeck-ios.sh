#!/bin/bash
set -euo pipefail
# Separate output tree; never install/replace desktop apps or plugins.
repo="$(cd "$(dirname "$0")/.." && pwd)"
platform="${1:-device}"
case "$platform" in
  device) sdk=iphoneos ;;
  simulator) sdk=iphonesimulator ;;
  *) echo 'Usage: bash scripts/build-stemdeck-ios.sh [device|simulator]' >&2; exit 2 ;;
esac
export DEVELOPER_DIR="${DEVELOPER_DIR:-/Applications/Xcode.app/Contents/Developer}"
export PATH="/opt/homebrew/bin:/usr/bin:/bin:$PATH"
export CMAKE_BUILD_PARALLEL_LEVEL="${CMAKE_BUILD_PARALLEL_LEVEL:-4}"
build="${STEMDECK_IOS_BUILD_DIR:-$repo/build/native-ios-$platform}"
mkdir -p "$build"
# Check the actual output volume, including when the owner chooses an external
# drive. Preserve enough space for the device objects and the host's operation.
check_space() {
  local free_kb
  free_kb=$(df -Pk "$build" | awk 'NR==2 {print $4}')
  if [ "$free_kb" -lt 4194304 ]; then
    echo 'Native iOS build needs at least 4 GiB free on the build volume; no files were deleted.' >&2
    exit 3
  fi
}
check_space
cmake -S "$repo/plugins/stemdeck/mobile" -B "$build" -G Xcode \
  -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT="$sdk" \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=17.0 \
  -DCMAKE_XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED=NO \
  -DCMAKE_XCODE_ATTRIBUTE_DEBUG_INFORMATION_FORMAT=dwarf \
  -DSTEMDECK_MOBILE_ONNX="${STEMDECK_IOS_ONNX:-OFF}" \
  -DSTEMDECK_MOBILE_COREML="${STEMDECK_IOS_COREML:-ON}" \
  -DSTEMDECK_MOBILE_NATIVE_QA="${STEMDECK_IOS_NATIVE_QA:-OFF}" \
  -DSTEMDECK_MOBILE_BUNDLE_MODEL="${STEMDECK_IOS_BUNDLE_MODEL:-OFF}" \
  -DCMAKE_CXX_FLAGS_RELEASE='-O1 -DNDEBUG -g0' \
  -DCMAKE_C_FLAGS_RELEASE='-O1 -DNDEBUG -g0'
check_space
# CMake translates its parallel setting to Xcode's -jobs. Passing -jobs again
# after -- makes Xcode reject the build before compiling a single source file.
cmake --build "$build" --config Release --target StemDeckNativeMobile_Standalone \
  --parallel "$CMAKE_BUILD_PARALLEL_LEVEL" -- CODE_SIGNING_ALLOWED=NO
echo 'Unsigned native iOS build only. Requires provisioning and device validation before distribution.'
