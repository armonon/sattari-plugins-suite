#!/usr/bin/env bash
# =============================================================================
#  Sattari Audio - reusable plugin machine-validation path
# -----------------------------------------------------------------------------
#  The codesign + auval + pluginval gate, lifted out of the per-plugin scripts so
#  every product validates through one path. This is a MACHINE gate only: it
#  proves the bundle is signed and the plugin is well-behaved (pluginval,
#  strictness 10 by default). It is NOT a sale-ready claim - manual DAW smoke + real-material
#  listening are still required per docs/plugin-build-standard.md.
#
#  Usage:
#     scripts/validate_plugin.sh <artefacts-Release-dir> [AU_TYPE AU_SUBTYPE [AU_MANUFACTURER]]
#
#  Examples:
#     scripts/validate_plugin.sh build/sub-conjurer/SubConjurer_artefacts/Release aufx Sc01 Satr
#     scripts/validate_plugin.sh build/stemdeck/SattariStemDeck_artefacts/Release
# =============================================================================
set -euo pipefail

dir="${1:?usage: validate_plugin.sh <artefacts Release dir> [auType auSubtype [auManufacturer]]}"
au_type="${2:-}"
au_sub="${3:-}"
au_manu="${4:-Satr}"
fail=0

echo "== Sattari plugin validation (machine gate only; not a sale-ready claim) =="
echo "   target dir: $dir"

if [ ! -d "$dir" ]; then
  echo "ERROR: artefacts dir not found: $dir" >&2
  exit 2
fi

# 1) codesign every built bundle (AU component, VST3, Standalone app).
found_any=0
while IFS= read -r bundle; do
  found_any=1
  echo "== codesign --verify: $bundle =="
  codesign --verify --deep --strict --verbose=2 "$bundle" || fail=1
done < <(find "$dir" -maxdepth 4 \( -name '*.component' -o -name '*.vst3' -o -name '*.app' \) 2>/dev/null)
if [ "$found_any" -eq 0 ]; then
  echo "WARNING: no .component/.vst3/.app bundles found under $dir"
fi

# macOS opens an AU by its type codes, not by path: auval and pluginval always get
# the INSTALLED copy. Only trust them when that copy is the one built here.
au_is_installed() {  # au_is_installed <built.component>
  local name exe copy
  name="$(basename "$1")"
  exe="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleExecutable' "$1/Contents/Info.plist" 2>/dev/null)"
  for copy in "$HOME/Library/Audio/Plug-Ins/Components/$name" "/Library/Audio/Plug-Ins/Components/$name"; do
    if [ -d "$copy" ]; then
      cmp -s "$copy/Contents/MacOS/$exe" "$1/Contents/MacOS/$exe"; return
    fi
  done
  return 1
}
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
built_au="$(find "$dir" -maxdepth 4 -name '*.component' 2>/dev/null | head -1)"

# 2) auval, if an AU was built and the type/subtype were provided.
if [ -n "$au_type" ] && [ -n "$au_sub" ]; then
  if [ -n "$built_au" ] && ! au_is_installed "$built_au"; then
    echo "auval SKIPPED: the installed AU is missing or is a different build, so auval would not test $built_au"
  elif command -v auval >/dev/null 2>&1; then
    echo "== auval -v $au_type $au_sub $au_manu =="
    auval -v "$au_type" "$au_sub" "$au_manu" || fail=1
  else
    echo "auval not available on this machine; skipping AU validation"
  fi
else
  echo "no AU type/subtype passed; skipping auval (pass e.g. 'aufx Sc01 Satr')"
fi

# 2b) Songboard's AU from its file, whatever is installed. (The check knows
#     Songboard's window size, so it is not run on the other plug-ins.)
if [[ "$built_au" == *"Sattari Songboard.component" ]]; then
  echo "== AU check from file: $built_au =="
  "$here/check_au_uninstalled.sh" "$built_au" || fail=1
fi

# 3) pluginval on every built VST3 and AU. Strictness defaults to 10 (the
#    highest); set PLUGINVAL_STRICTNESS to lower it. Logs go next to the bundles
#    when PLUGINVAL_LOG_DIR is set.
pv="${PLUGINVAL:-/Applications/pluginval.app/Contents/MacOS/pluginval}"
strictness="${PLUGINVAL_STRICTNESS:-10}"
if [ -x "$pv" ]; then
  while IFS= read -r plug; do
    if [[ "$plug" == *.component ]] && ! au_is_installed "$plug"; then
      echo "pluginval SKIPPED for the AU: it would test the installed copy, not $plug"
      continue
    fi
    echo "== pluginval --strictness-level $strictness: $plug =="
    pv_args=(--validate-in-process --strictness-level "$strictness" --timeout-ms "${PLUGINVAL_TIMEOUT_MS:-120000}")
    if [ -n "${PLUGINVAL_LOG_DIR:-}" ]; then
      mkdir -p "$PLUGINVAL_LOG_DIR"
      pv_args+=(--output-dir "$PLUGINVAL_LOG_DIR")
    fi
    "$pv" "${pv_args[@]}" "$plug" || fail=1
  done < <(find "$dir" -maxdepth 4 \( -name '*.vst3' -o -name '*.component' \) 2>/dev/null)
else
  echo "pluginval not installed at $pv; skipping (install to gate VST3/AU hygiene)"
fi

if [ "$fail" -ne 0 ]; then
  echo "VALIDATION FAILED (machine gate)"
  exit 1
fi
echo "VALIDATION PASSED (machine gate). Manual DAW + real-material listening still required before any sale-ready language."
