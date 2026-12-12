#!/bin/bash
# Installs the bundled Audio Units and VST3s for the current user. Each bundle is
# verified under a temporary name before it replaces an older version.
set -euo pipefail

SRC="$(cd "$(dirname "$0")" && pwd)"
DEST="$HOME/Library/Audio/Plug-Ins"

install_one() {
  local bundle="$1" folder="$2"
  local dir="$DEST/$folder" tmp="$DEST/$folder/.$1.installing"
  mkdir -p "$dir"
  rm -rf "$tmp"
  /usr/bin/ditto "$SRC/$bundle" "$tmp"
  /usr/bin/codesign --verify --deep --strict "$tmp"
  rm -rf "${dir:?}/$bundle"
  mv "$tmp" "$dir/$bundle"
}

for name in "Sattari Auto Pitch" "POLY"; do
  install_one "$name.component" Components
  install_one "$name.vst3" VST3
done
/usr/bin/killall -9 AudioComponentRegistrar 2>/dev/null || true

# Copies installed for all users load instead of these in some DAWs. Removing them
# needs an administrator, so only report them.
shared=""
for path in "/Library/Audio/Plug-Ins/Components/Sattari Auto Pitch.component" "/Library/Audio/Plug-Ins/VST3/Sattari Auto Pitch.vst3" \
            "/Library/Audio/Plug-Ins/Components/POLY.component" "/Library/Audio/Plug-Ins/VST3/POLY.vst3"; do
  [ -e "$path" ] && shared="$shared"$'\n'"$path"
done
if [ -n "$shared" ]; then
  echo "An older copy is also installed for all users. Delete it in Finder so your DAW loads this version:$shared"
fi
