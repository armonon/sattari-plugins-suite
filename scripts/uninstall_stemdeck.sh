#!/usr/bin/env bash
# Remove only the installed Songboard/StemDeck app, AU and VST3. User projects, recordings,
# snapshots, library metadata, and preferences are deliberately preserved.
set -euo pipefail

# Both names: the product was "Sattari StemDeck" before it was renamed
# "Sattari Songboard", and both may be on one Mac.
targets=()
for name in "Sattari Songboard" "Sattari StemDeck"; do
  targets+=(
    "/Applications/$name.app"
    "/Library/Audio/Plug-Ins/Components/$name.component"
    "/Library/Audio/Plug-Ins/VST3/$name.vst3"
    "$HOME/Applications/$name.app"
    "$HOME/Library/Audio/Plug-Ins/Components/$name.component"
    "$HOME/Library/Audio/Plug-Ins/VST3/$name.vst3"
  )
done

found=0
for target in "${targets[@]}"; do
  if [[ -e "$target" ]]; then
    found=1
    if [[ -w "$(dirname "$target")" ]]; then
      /bin/rm -rf -- "$target"
    else
      sudo /bin/rm -rf -- "$target"
    fi
    echo "Removed $target"
  fi
done

# Forget the installer receipts so a later install is treated as fresh.
for receipt in com.sattari.songboard.pkg.app com.sattari.songboard.pkg.au com.sattari.songboard.pkg.vst3; do
  if pkgutil --pkg-info "$receipt" >/dev/null 2>&1; then
    sudo pkgutil --forget "$receipt" >/dev/null || true
  fi
done
/usr/bin/killall -9 AudioComponentRegistrar >/dev/null 2>&1 || true

if [[ "$found" -eq 0 ]]; then
  echo "Sattari Songboard was not installed in the standard app or plug-in locations."
fi
echo "Recordings, projects, snapshots, and preferences were preserved."
