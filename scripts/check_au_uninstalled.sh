#!/usr/bin/env bash
# Test a built Audio Unit from its file, without installing it or touching any
# installed copy. auval and pluginval cannot do this: macOS gives them the
# installed AU whatever path they are handed. See check_au_uninstalled.mm.
#
# Usage: scripts/check_au_uninstalled.sh "<path>/Sattari Songboard.component"
# The plug-in runs with a throwaway home folder, so it does not read or write the
# user's own Songboard settings. CHECK_AU_ARCH=x86_64 tests the Intel half.
set -euo pipefail
[[ $# -eq 1 && -d "$1" ]] || { echo "usage: $0 <plugin.component>" >&2; exit 2; }

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
arch="${CHECK_AU_ARCH:-$(uname -m)}"
work="$(mktemp -d "${TMPDIR:-/tmp}/songboard-aucheck.XXXXXX")"
trap 'rm -rf "$work"' EXIT

clang++ -arch "$arch" -mmacosx-version-min=13.3 -std=c++17 -fobjc-arc -O1 \
  -Wno-deprecated-declarations "$here/check_au_uninstalled.mm" -o "$work/check_au" \
  -framework AudioToolbox -framework AudioUnit -framework CoreAudio -framework Cocoa
mkdir -p "$work/home/Library"
HOME="$work/home" CFFIXED_USER_HOME="$work/home" "$work/check_au" "$1"
