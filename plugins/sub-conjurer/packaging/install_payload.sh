#!/bin/bash
# Installs the bundled Audio Unit and VST3 for the current user. Each bundle is
# verified and copied to a temporary name before replacing an older version.
set -euo pipefail

SRC="$(cd "$(dirname "$0")" && pwd)"
DEST="$HOME/Library/Audio/Plug-Ins"

install_one() {
  local bundle="$1" folder="$2"
  local dir="$DEST/$folder"
  local tmp="$dir/.$bundle.installing"
  mkdir -p "$dir"
  rm -rf "$tmp"
  /usr/bin/ditto "$SRC/$bundle" "$tmp"
  /usr/bin/codesign --verify --deep --strict "$tmp"
  rm -rf "${dir:?}/$bundle"
  mv "$tmp" "$dir/$bundle"
}

install_one "Sub Conjurer.component" Components
install_one "Sub Conjurer.vst3" VST3
/usr/bin/killall -9 AudioComponentRegistrar 2>/dev/null || true
