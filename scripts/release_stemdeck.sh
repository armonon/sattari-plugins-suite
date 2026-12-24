#!/usr/bin/env bash
# =============================================================================
#  Sattari Songboard (formerly StemDeck) - signed, notarized macOS release
# -----------------------------------------------------------------------------
#  contract gates -> then for VST3, app and AU, one at a time to save disk:
#  build, stage, self-contain ONNX, Info.plist fixes, Developer ID sign (inside
#  out, hardened runtime), audit, notarize, staple, component .pkg, clean up ->
#  one .pkg -> sign -> notarize -> staple -> .dmg (pkg + read me) -> sign ->
#  notarize -> staple -> Gatekeeper.
#
#  Usage:
#    scripts/release_stemdeck.sh [options] [output-dir]
#
#  Options:
#    --dry-run      Do everything that needs no Apple credentials: ad-hoc sign,
#                   build an UNSIGNED pkg and dmg, run every check. Output is
#                   named *-UNSIGNED-DRYRUN-* and must never be distributed.
#    --skip-build   Reuse the artefacts already in the build dir.
#    --keep-build   Keep test programs and built bundles once they are used
#                   (several GB more disk).
#    --choice X     Which AI models ship, as one of the four release choices:
#                     a  all models         b  no Demucs
#                     c  no Demucs, no key model
#                     d  no model with an open licence question (today: none)
#    --models LIST  Which AI models ship, comma separated: demucs,scnet,beat,key
#                   (default: all four), or none. One left out is neither copied
#                   nor built in, and the audit fails if it turns up anyway.
#                     demucs  stems, ONNX: Intel Macs and macOS 13
#                     scnet   stems, Core ML: Apple silicon, macOS 14+
#                     beat    beats and tempo (beat_this)
#                     key     musical key (keynet)
#                   What users lose, and the licence facts, for each choice:
#                   docs/release/MODEL-LICENCES.md
#    --skip-gates   Skip the contract suite and real-time soak (the audit file
#                   says so; a real release should not use this).
#
#  Real releases need (all three are looked up, never typed in here):
#    SATTARI_DEV_APP_ID        "Developer ID Application: Name (TEAMID)"
#    SATTARI_DEV_INSTALLER_ID  "Developer ID Installer: Name (TEAMID)"
#    SATTARI_NOTARY_PROFILE    a notarytool keychain profile, made once with
#                              xcrun notarytool store-credentials <name> ...
#  Environment:
#    STEMDECK_RELEASE_BUILD_DIR  build dir (default build/stemdeck-release)
#    STEMDECK_RELEASE_VERSION    must equal the version CMake built (checked)
#    SATTARI_USE_ONNX            ON (default) / OFF
#    STEMDECK_MODELS             same as --models
#    STEMDECK_NATIVE_COREML=OFF  older switch, same as leaving out scnet (Core ML
#                                stems need Xcode to build)
#    STEMDECK_BUNDLE_MODELS=OFF  older switch, same as leaving out the other three
#    STEMDECK_MAX_MACOS_FLOOR    block the release if the build needs a newer macOS
#                                than this (default 13.3)
#    STEMDECK_GATE_SONG          a real song: also run StemDeckNativeStems on it
#    JOBS                        build parallelism (default 4)
#
#  It refuses to fall back to ad-hoc signing in a real run: a real run produces
#  a notarized, stapled release or nothing.
# =============================================================================
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
pkg_assets="$repo_root/packaging/songboard"

dry_run=0; skip_build=0; keep_build=0; skip_gates=0; output_dir=""; models_arg="${STEMDECK_MODELS:-}"
while [[ $# -gt 0 ]]; do
  case "$1" in
    --dry-run) dry_run=1 ;;
    --skip-build) skip_build=1 ;;
    --keep-build) keep_build=1 ;;
    --choice|--choice=*)
      c="${1#*=}"; [[ "$1" == *=* ]] || { [[ $# -ge 2 ]] || { echo "--choice needs a, b, c or d" >&2; exit 2; }; c="$2"; shift; }
      case "$c" in
        a) models_arg="demucs,scnet,beat,key" ;; b) models_arg="scnet,beat,key" ;;
        c) models_arg="scnet,beat" ;; d) models_arg="none" ;;
        *) echo "--choice needs a, b, c or d" >&2; exit 2 ;;
      esac ;;
    --skip-gates) skip_gates=1 ;;
    --models) [[ $# -ge 2 ]] || { echo "--models needs a list" >&2; exit 2; }; models_arg="$2"; shift ;;
    --models=*) models_arg="${1#*=}" ;;
    -h|--help) sed -n '2,62p' "$0"; exit 0 ;;
    -*) echo "unknown option: $1" >&2; exit 2 ;;
    *) output_dir="$1" ;;
  esac
  shift
done

build_dir="${STEMDECK_RELEASE_BUILD_DIR:-$repo_root/build/stemdeck-release}"
output_dir="${output_dir:-$repo_root/build/releases}"
use_onnx="${SATTARI_USE_ONNX:-ON}"
# Which models ship. --models / STEMDECK_MODELS decides; without it, all that the
# older switches allow.
if [[ -z "$models_arg" ]]; then
  models_arg=""
  [[ "${STEMDECK_BUNDLE_MODELS:-$use_onnx}" != ON ]] || models_arg="demucs,beat,key"
  [[ "${STEMDECK_NATIVE_COREML:-$use_onnx}" != ON ]] || models_arg="${models_arg:+$models_arg,}scnet"
  models_arg="${models_arg:-none}"
fi
ship_demucs=OFF; ship_scnet=OFF; ship_beat=OFF; ship_key=OFF
for m in ${models_arg//,/ }; do
  case "$m" in
    demucs) ship_demucs=ON ;; scnet) ship_scnet=ON ;; beat) ship_beat=ON ;; key) ship_key=ON ;;
    none) [[ "$models_arg" == none ]] || { echo "--models none cannot be combined" >&2; exit 2; } ;;
    *) echo "unknown model '$m' (demucs, scnet, beat, key, none)" >&2; exit 2 ;;
  esac
done
use_coreml="$ship_scnet"
onnx_models=""; left_out=""
add_model() { if [[ "$1" == ON ]]; then onnx_models="$onnx_models $2"; else left_out="$left_out $2"; fi; }
add_model "$ship_demucs" neural-model.onnx
add_model "$ship_beat" beat-model.onnx
add_model "$ship_key" keynet.onnx
onnx_models="${onnx_models# }"; left_out="${left_out# }"
if [[ -n "$onnx_models" && "$use_onnx" != ON ]]; then
  echo "SATTARI_USE_ONNX=$use_onnx cannot run: $onnx_models" >&2; exit 2
fi
bundle_models=OFF; [[ -z "$onnx_models" ]] || bundle_models=ON
# Parts whose licence texts must ship (packaging/songboard/notices.txt).
export NOTICES_PARTS=""
[[ "$use_onnx" != ON ]]    || NOTICES_PARTS="onnx"
[[ "$ship_demucs" != ON ]] || NOTICES_PARTS="$NOTICES_PARTS demucs"
[[ "$ship_scnet" != ON ]]  || NOTICES_PARTS="$NOTICES_PARTS scnet"
[[ "$ship_beat" != ON ]]   || NOTICES_PARTS="$NOTICES_PARTS beat"
max_floor="${STEMDECK_MAX_MACOS_FLOOR:-13.3}"
coreml_package="$repo_root/plugins/stemdeck/native/Models/scnet_coreml.mlpackage"
product="Sattari Songboard"
file_stem="Sattari-Songboard"
helper_name="StemDeckPluginSandbox"
app_ent="$pkg_assets/app.entitlements"
helper_ent="$pkg_assets/helper.entitlements"

say()  { printf '\n== %s\n' "$*"; }
die()  { echo "RELEASE BLOCKED: $*" >&2; exit 1; }
free_mb() { df -m "$repo_root" | awk 'NR==2 {print $4}'; }
# The only way this script frees disk while it runs: one named item directly inside
# its own work folder, or inside a build folder that this script made itself.
drop() {  # drop <path>
  local p="${1:?drop needs a path}"
  case "$p" in *..*) die "refusing to delete $p" ;; esac
  case "$p" in
    "${work:?}"/?*) ;;
    "${build_dir:?}"/?*) [[ -f "$build_dir/$own_build_mark" ]] || return 0 ;;
    *) die "refusing to delete $p" ;;
  esac
  /bin/rm -rf -- "${p:?}"
}
own_build_mark=".made-by-release-script"

# ── 1. Preflight: tools, assets and (real run) credentials, before any build ──
for tool in cmake ninja codesign pkgbuild productbuild productsign hdiutil xcrun lipo otool plutil; do
  command -v "$tool" >/dev/null 2>&1 || die "missing required tool: $tool"
done
for f in "$app_ent" "$helper_ent" "$pkg_assets/installer/welcome.html" \
         "$pkg_assets/installer/conclusion.html" "$repo_root/LICENSE"; do
  [[ -f "$f" ]] || die "missing release asset: $f"
done
plutil -lint "$app_ent" "$helper_ent" >/dev/null
"$repo_root/scripts/third_party_notices.sh" check || die "third-party licence texts are incomplete (packaging/songboard/notices.txt)"
echo "AI models in this release: ${models_arg}"
if [[ "$ship_demucs" == OFF && "$ship_scnet" == OFF ]]; then
  echo "NOTE: no AI stems on any Mac in this release."
elif [[ "$ship_demucs" == OFF ]]; then
  echo "NOTE: no AI stems on Intel Macs or macOS 13 in this release (no Demucs)."
fi

need_mb="${STEMDECK_RELEASE_NEED_MB:-8000}"
[[ "$(free_mb)" -ge "$need_mb" ]] \
  || die "only $(free_mb) MB free, and a release needs about $need_mb MB (STEMDECK_RELEASE_NEED_MB)"

if [[ "$dry_run" == 1 ]]; then
  sign_id="-"
  echo "DRY RUN: ad-hoc signatures, unsigned pkg/dmg, no notarization. NOT FOR DISTRIBUTION."
else
  missing=""
  [[ -n "${SATTARI_DEV_APP_ID:-}" ]] || missing="$missing SATTARI_DEV_APP_ID"
  [[ -n "${SATTARI_DEV_INSTALLER_ID:-}" ]] || missing="$missing SATTARI_DEV_INSTALLER_ID"
  [[ -n "${SATTARI_NOTARY_PROFILE:-}" ]] || missing="$missing SATTARI_NOTARY_PROFILE"
  if [[ -n "$missing" ]]; then
    echo "Not set:$missing" >&2
    echo "Run scripts/sign_preflight.sh to see what this Mac has, or use --dry-run." >&2
    exit 2
  fi
  identities="$(security find-identity -v 2>/dev/null)"
  grep -qF "\"$SATTARI_DEV_APP_ID\"" <<<"$identities" || die "signing identity not in keychain: $SATTARI_DEV_APP_ID"
  grep -qF "\"$SATTARI_DEV_INSTALLER_ID\"" <<<"$identities" || die "installer identity not in keychain: $SATTARI_DEV_INSTALLER_ID"
  [[ "$SATTARI_DEV_APP_ID" == "Developer ID Application:"* ]] || die "SATTARI_DEV_APP_ID must be a Developer ID Application identity"
  [[ "$SATTARI_DEV_INSTALLER_ID" == "Developer ID Installer:"* ]] || die "SATTARI_DEV_INSTALLER_ID must be a Developer ID Installer identity (a '3rd Party Mac Developer Installer' cert is for the App Store only)"
  xcrun notarytool history --keychain-profile "$SATTARI_NOTARY_PROFILE" >/dev/null 2>&1 \
    || die "notary profile '$SATTARI_NOTARY_PROFILE' does not work (xcrun notarytool store-credentials ...)"
  sign_id="$SATTARI_DEV_APP_ID"
fi

if [[ "$use_onnx" == ON ]]; then
  ls "$repo_root"/third_party/onnxruntime-osx-universal2-*/lib/libonnxruntime.dylib >/dev/null 2>&1 \
    || die "SATTARI_USE_ONNX=ON but no vendored ONNX Runtime (run scripts/fetch_onnxruntime.sh)"
fi
if [[ "$bundle_models" == ON ]]; then
  for model in $onnx_models; do
    [[ -s "$repo_root/models/$model" ]] || die "missing models/$model (provision approved weights first)"
  done
fi

if [[ "$use_coreml" == ON ]]; then
  [[ -s "$coreml_package/Manifest.json" ]] \
    || die "missing the Core ML stem model (run: python3 plugins/stemdeck/native/fetch_model.py, 34.5 MB)"
  # Same search as native/NativeStems.cmake: the compiler ships with Xcode only.
  coreml_tool="$(xcrun --find coremlcompiler 2>/dev/null || true)"
  [[ -x "$coreml_tool" ]] || coreml_tool="$(ls /Applications/Xcode*.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin/coremlcompiler 2>/dev/null | head -1 || true)"
  [[ -x "$coreml_tool" ]] || die "STEMDECK_NATIVE_COREML=ON needs Xcode (coremlcompiler not found)"
fi
if [[ -n "${STEMDECK_GATE_SONG:-}" ]]; then
  [[ -f "$STEMDECK_GATE_SONG" ]] || die "STEMDECK_GATE_SONG is not a file: $STEMDECK_GATE_SONG"
fi

# ── 2. Build + gates ──────────────────────────────────────────────────────────
cd "$repo_root"
if [[ "$skip_build" == 0 ]]; then
  say "configure + build ($build_dir)"
  cmake_args=(
    -S plugins/stemdeck -B "$build_dir" -G Ninja
    -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
    -DSATTARI_COPY_PLUGIN_AFTER_BUILD=OFF
    -DSTEMDECK_TESTS_NATIVE_ARCH=ON   # ctest runs this Mac's half only, so build only that
    "-DSATTARI_UNIVERSAL=${STEMDECK_RELEASE_UNIVERSAL:-ON}"   # OFF: quick rehearsal, refused for a real release
    "-DSATTARI_USE_ONNX=${use_onnx}"
    "-DSTEMDECK_BUNDLE_MODELS=${bundle_models}"
    "-DSTEMDECK_BUNDLE_MODEL_FILES=${onnx_models// /;}"
    "-DSTEMDECK_NATIVE_COREML=${use_coreml}"
  )
  # Off by default: the cache takes GBs outside the build folder, and a release should
  # come from a clean compile.
  if [[ "${STEMDECK_RELEASE_CCACHE:-OFF}" == ON ]] && command -v ccache >/dev/null 2>&1; then
    cmake_args+=(-DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache)
  fi
  if [[ ! -d "$build_dir" ]]; then mkdir -p "$build_dir"; touch "$build_dir/$own_build_mark"; fi
  cmake "${cmake_args[@]}"
fi
work="$(mktemp -d "${TMPDIR:-/tmp}/songboard-release.XXXXXX")"
# Most disk our own files take at any moment (copy-on-write copies count in full, so
# the true figure is lower). Sampled in the background, printed into the audit.
echo 0 > "$work/peak_mb"; free_mb > "$work/least_free_mb"
# Files come and go while du reads, so its own exit code means nothing here.
ours_mb() { { du -sm "$build_dir" "$work" "$output_dir" 2>/dev/null || true; } | awk '{n+=$1} END {print n+0}'; }
meter_loop() {
  local now
  while [[ -f "$work/peak_mb" ]]; do
    now="$(ours_mb)"
    if [[ -f "$work/peak_mb" && "$now" -gt "$(cat "$work/peak_mb")" ]]; then echo "$now" > "$work/peak_mb"; fi
    now="$(free_mb)"
    if [[ -f "$work/peak_mb" && "$now" -lt "$(cat "$work/least_free_mb")" ]]; then echo "$now" > "$work/least_free_mb"; fi
    sleep 3
  done
}
meter_loop 2>/dev/null &
meter=$!
disown "$meter"
trap 'kill "$meter" 2>/dev/null || true; rm -rf "$work"' EXIT
disk() { echo "$1: ours $(ours_mb) MB, free $(free_mb) MB" | tee -a "$work/disk.txt"; }
disk "start"
native_gate="NOT RUN (set STEMDECK_GATE_SONG)"
if [[ "$skip_gates" == 0 ]]; then
  say "contract gates"
  cmake --build "$build_dir" --target StemDeckContractSuite -j "${JOBS:-4}"
  ctest --test-dir "$build_dir" --output-on-failure -L contract
  # Refuse to certify callback timing on an ordinary-priority thread.
  "$build_dir/StemDeckRtSafety" --soak-seconds "${STEMDECK_SOAK_SECONDS:-120}" --audio-priority
  if [[ "$use_coreml" == ON && -n "${STEMDECK_GATE_SONG:-}" ]]; then
    cmake --build "$build_dir" --target StemDeckNativeStems -j "${JOBS:-4}"
    "$build_dir/StemDeckNativeStems" "$STEMDECK_GATE_SONG"
    native_gate="passed"
  fi
else
  echo "WARNING: --skip-gates: contract suite and real-time soak NOT run for this build."
fi
disk "after the gates"
if [[ "$skip_build" == 0 && "$keep_build" == 0 ]]; then
  # The test programs have done their job. Ninja makes them again when asked.
  for d in "$build_dir"/CMakeFiles/StemDeck*.dir "$build_dir"/StemDeck*; do
    case "$d" in */StemDeckPluginSandbox*) continue ;; esac
    if [[ -e "$d" ]]; then drop "$d"; fi
  done
  disk "tests removed"
fi

release_dir="$build_dir/SattariStemDeck_artefacts/Release"
src_app="$release_dir/Standalone/$product.app"
src_au="$release_dir/AU/$product.component"
src_vst3="$release_dir/VST3/$product.vst3"

build_format() {  # build_format <Standalone|AU|VST3> <bundle>
  if [[ "$skip_build" == 0 ]]; then
    say "build $1"
    cmake --build "$build_dir" --target "SattariStemDeck_$1" -j "${JOBS:-4}"
  fi
  [[ -x "$2/Contents/MacOS/$product" ]] || die "missing built bundle or its executable: $2"
}
# The VST3 goes first: the contract suite has already built it.
build_format VST3 "$src_vst3"

built_version="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' "$src_vst3/Contents/Info.plist")"
version="${STEMDECK_RELEASE_VERSION:-$built_version}"
[[ "$version" == "$built_version" ]] \
  || die "STEMDECK_RELEASE_VERSION=$version but the build says $built_version (set project(VERSION) in plugins/stemdeck/CMakeLists.txt)"
bundle_id="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleIdentifier' "$src_vst3/Contents/Info.plist")"
minos="$(otool -l "$src_vst3/Contents/MacOS/$product" | awk '/minos/{print $2; exit}')"
archs="$(lipo -archs "$src_vst3/Contents/MacOS/$product")"
[[ -n "$minos" ]] || die "could not read the deployment target of the built binary"
[[ "$(printf '%s\n%s\n' "$minos" "$max_floor" | sort -V | tail -1)" == "$max_floor" ]] \
  || die "this build needs macOS $minos, above the agreed floor $max_floor (STEMDECK_MAX_MACOS_FLOOR)"
if [[ "$dry_run" == 0 ]]; then
  for a in arm64 x86_64; do
    grep -qw "$a" <<<"$archs" || die "the build has no $a half (archs: $archs)"
  done
fi
# --skip-build may point at a build configured differently: trust its cache.
built_coreml="$(sed -n 's/^STEMDECK_NATIVE_COREML:BOOL=//p' "$build_dir/CMakeCache.txt" 2>/dev/null || true)"
[[ "${built_coreml:-OFF}" == "$use_coreml" ]] \
  || die "STEMDECK_NATIVE_COREML=$use_coreml but $build_dir was built with ${built_coreml:-OFF}"

suffix=""
[[ "$dry_run" == 1 ]] && suffix="-UNSIGNED-DRYRUN"
out="$output_dir/$file_stem-$version$suffix"
rm -rf "$out"
mkdir -p "$out"
audit="$out/audit.txt"
{
  echo "Sattari Songboard $version release audit"
  echo "date_utc: $(date -u +%Y-%m-%dT%H:%M:%SZ)"
  echo "source_commit: $(git rev-parse --short HEAD 2>/dev/null || echo unknown)$(git diff --quiet 2>/dev/null || echo ' (+uncommitted changes)')"
  echo "mode: $([[ "$dry_run" == 1 ]] && echo 'DRY RUN (ad-hoc, unsigned, not notarized)' || echo 'release')"
  echo "gates: $([[ "$skip_gates" == 1 ]] && echo 'SKIPPED' || echo 'contract suite + RT soak passed')"
  echo "bundle_id: $bundle_id   min_macos: $minos   archs: $archs"
  [[ "$skip_build$skip_gates" != 00 ]] || echo "tests ran on: $(uname -m) (the product is built for: $archs)"
  echo "onnx: $use_onnx   models: demucs=$ship_demucs scnet=$ship_scnet beat=$ship_beat key=$ship_key"
  echo "  (scnet: arm64 half only, macOS 14+ at run time)"
  [[ "$use_coreml" == OFF ]] || echo "coreml_real_song_gate: $native_gate"
} > "$audit"

# ── 3. What happens to each bundle ─────────────────────────────────────────────
# One at a time, so only one staged copy and one set of models is on disk at once.
# These belong in sattari_add_plugin()/CMake (MICROPHONE_PERMISSION_ENABLED,
# MICROPHONE_PERMISSION_TEXT, COPYRIGHT); until they are there, set them here on
# the staged copy, and never overwrite a value the build already provides.
plist_default() {  # plist key type value
  if ! /usr/libexec/PlistBuddy -c "Print :$2" "$1" >/dev/null 2>&1; then
    /usr/libexec/PlistBuddy -c "Add :$2 $3 $4" "$1"
  elif [[ "$(/usr/libexec/PlistBuddy -c "Print :$2" "$1")" == "" ]]; then
    /usr/libexec/PlistBuddy -c "Set :$2 $4" "$1"
  fi
}
copyright="Copyright © 2026 Sattari Audio. Free software under the GNU GPL v3."

# Sign, inside out.
cs() {  # cs <path> [entitlements] [identifier]
  local args=(--force --options runtime --sign "$sign_id")
  [[ "$dry_run" == 1 ]] || args+=(--timestamp)
  [[ -n "${2:-}" ]] && args+=(--entitlements "$2")
  [[ -n "${3:-}" ]] && args+=(--identifier "$3")
  codesign "${args[@]}" "$1"
}
sign_bundle() {  # sign_bundle <bundle> <main-entitlements or "">
  local b="$1" main_ent="$2" f
  # Every loose dylib / framework first.
  while IFS= read -r f; do cs "$f"; done < <(find "$b/Contents" -type f -name '*.dylib')
  while IFS= read -r f; do cs "$f"; done < <(find "$b/Contents" -type d -name '*.framework')
  # The plug-in sandbox helper is its own executable: own identifier, own
  # entitlements. Signing only the outer bundle leaves it ad-hoc and fails
  # notarization.
  if [[ -f "$b/Contents/MacOS/$helper_name" ]]; then
    cs "$b/Contents/MacOS/$helper_name" "$helper_ent" "$bundle_id.PluginSandbox"
  fi
  cs "$b" "$main_ent"
  codesign --verify --deep --strict --verbose=2 "$b"
}

notarize() {  # notarize <file> <label>
  local file="$1" label="$2" json id status
  say "notarize $label"
  json="$(xcrun notarytool submit "$file" --keychain-profile "$SATTARI_NOTARY_PROFILE" \
          --wait --output-format json)" || true
  echo "$json" > "$out/notary-$label.json"
  id="$(plutil -extract id raw -o - - <<<"$json" 2>/dev/null || true)"
  status="$(plutil -extract status raw -o - - <<<"$json" 2>/dev/null || true)"
  if [[ -n "$id" ]]; then
    xcrun notarytool log "$id" --keychain-profile "$SATTARI_NOTARY_PROFILE" \
      "$out/notary-$label-log.json" >/dev/null 2>&1 || true
  fi
  echo "notarization $label: ${status:-no status} (id ${id:-none})" | tee -a "$audit"
  [[ "$status" == "Accepted" ]] || die "notarization of $label was not accepted; see $out/notary-$label-log.json"
}

audit_fail=0
afail() { echo "FAIL: $*" | tee -a "$audit" >&2; audit_fail=1; }
team_expected=""
[[ "$dry_run" == 1 ]] || team_expected="$(sed -E 's/.*\(([A-Z0-9]{10})\)$/\1/' <<<"$sign_id")"

# Audit what will actually ship.
audit_bundle() {  # audit_bundle <bundle>
  local b="$1" name rel f f_archs f_minos sig flags team ident ents a m dep rp strings_out model
  name="$(basename "$b")"
  {
    echo
    echo "### $name"
    echo "Info.plist:"; plutil -p "$b/Contents/Info.plist" | sed 's/^/  /'
    echo "size: $(du -sh "$b" | cut -f1)"
  } >> "$audit"
  while IFS= read -r f; do
    file "$f" | grep -q 'Mach-O' || continue
    rel="${f#$b/}"
    f_archs="$(lipo -archs "$f")"
    f_minos="$(otool -l "$f" | awk '/minos/{print $2}' | sort -u | tr '\n' ' ')"
    sig="$(codesign -dvv "$f" 2>&1)"
    flags="$(sed -n 's/.*flags=\(0x[0-9a-f]*\)(\([^)]*\)).*/\2/p' <<<"$sig")"
    team="$(sed -n 's/^TeamIdentifier=//p' <<<"$sig")"
    ident="$(sed -n 's/^Identifier=//p' <<<"$sig")"
    ents="$(codesign -d --entitlements - --xml "$f" 2>/dev/null | plutil -convert json -o - - 2>/dev/null || echo '{}')"
    echo "  $rel: archs=[$f_archs] minos=[${f_minos% }] id=$ident team=$team flags=$flags entitlements=$ents" >> "$audit"
    for a in $archs; do grep -qw "$a" <<<"$f_archs" || afail "$name/$rel lacks $a"; done
    # A library may support an older macOS than the app, never need a newer one.
    for m in $f_minos; do
      [[ "$(printf '%s\n%s\n' "$m" "$minos" | sort -V | tail -1)" == "$minos" ]] \
        || afail "$name/$rel needs macOS $m, newer than the app's $minos"
    done
    [[ -n "${f_minos% }" ]] || afail "$name/$rel has no deployment target"
    grep -q runtime <<<"$flags" || afail "$name/$rel is not signed with the hardened runtime"
    if [[ -n "$team_expected" && "$team" != "$team_expected" ]]; then afail "$name/$rel team $team != $team_expected"; fi
    # Every load command must resolve inside the bundle or the OS.
    while IFS= read -r dep; do
      case "$dep" in
        /System/*|/usr/lib/*|@rpath/*|@loader_path/*|@executable_path/*) ;;
        *) afail "$name/$rel links outside the bundle: $dep" ;;
      esac
      # An @rpath library must really be in the bundle, or macOS refuses to load it.
      case "$dep" in
        @rpath/*)
          [[ -f "$b/Contents/Frameworks/${dep#@rpath/}" ]] || afail "$name/$rel needs $dep, which is not in Contents/Frameworks" ;;
      esac
    # Dependency lines start with a tab; headers (one per arch) do not.
    done < <(otool -L "$f" | grep $'^\t' | awk '{print $1}' | sort -u)
    while IFS= read -r rp; do
      case "$rp" in /*) afail "$name/$rel has absolute rpath $rp" ;; esac
    done < <(otool -l "$f" | awk '/LC_RPATH/{w=1;next} w&&/ path /{l=$0;sub(/^[[:space:]]*path /,"",l);sub(/ \(offset.*$/,"",l);print l;w=0}')
    strings_out="$(strings -a "$f" | grep -E '^/Users/[A-Za-z0-9._-]+/[A-Za-z]' | head -3 || true)"
    [[ -z "$strings_out" ]] || echo "  note: $rel embeds build-machine paths (e.g. ${strings_out%%$'\n'*}); harmless, but leaks the build path" >> "$audit"
  done < <(find "$b/Contents" -type f \( -perm -u+x -o -name '*.dylib' \))
  for model in $onnx_models; do
    if [[ -f "$b/Contents/Resources/$model" ]] && cmp -s "$b/Contents/Resources/$model" "$repo_root/models/$model"; then
      echo "  model $model: present, identical to models/$model" >> "$audit"
    else
      afail "$name lacks models/$model or it differs from the repo copy"
    fi
  done
  for model in $left_out; do
    if [[ -e "$b/Contents/Resources/$model" ]]; then
      afail "$name contains $model, which this release leaves out"
    else
      echo "  model $model: left out" >> "$audit"
    fi
  done
  if [[ "$use_coreml" == ON ]]; then
    if diff -rq "$b/Contents/Resources/scnet_coreml.mlmodelc" \
         "$build_dir/native-model-macOS/scnet_coreml.mlmodelc" >/dev/null 2>&1; then
      echo "  model scnet_coreml.mlmodelc: present, identical to the compiled model" >> "$audit"
    else
      afail "$name lacks scnet_coreml.mlmodelc or it differs from the compiled model"
    fi
  elif [[ -e "$b/Contents/Resources/scnet_coreml.mlmodelc" ]]; then
    afail "$name contains scnet_coreml.mlmodelc, which this release leaves out"
  else
    echo "  model scnet_coreml.mlmodelc: left out" >> "$audit"
  fi
  # Any other model file is one nobody decided to ship.
  while IFS= read -r f; do
    case " $onnx_models $left_out " in *" $(basename "$f") "*) ;; *) afail "$name contains an unlisted model: ${f#$b/}" ;; esac
  done < <(find "$b/Contents" -name '*.onnx' -o -name '*.mlpackage' -o -name '*.mlmodel' -o -name '*.pt' -o -name '*.th')
  "$repo_root/scripts/third_party_notices.sh" verify "$b/Contents/Resources/Licenses" 2>>"$audit" \
    || afail "$name lacks a third-party licence text (named in $audit)"
}

component_pkg() {  # component_pkg <bundle> <install-dir> <pkg-id> <out.pkg> <scripts-dir>
  local bundle="$1" dest="$2" id="$3" pkg="$4" scripts="$5"
  local root="$work/root-$id" plist="$work/comp-$id.plist"
  mkdir -p "$root"
  mv "$bundle" "$root/"   # its last use
  pkgbuild --analyze --root "$root" "$plist" >/dev/null
  # Without this, Installer "relocates" onto any bundle with the same id that
  # it finds anywhere on the disk. All three formats share one bundle id, so a
  # relocatable component could land in the wrong place entirely.
  local i=0
  while /usr/libexec/PlistBuddy -c "Print :$i" "$plist" >/dev/null 2>&1; do
    # --analyze omits BundleIsRelocatable for non-app bundles, so delete + add.
    for kv in "BundleIsRelocatable bool false" "BundleIsVersionChecked bool false" \
              "BundleOverwriteAction string upgrade"; do
      set -- $kv
      /usr/libexec/PlistBuddy -c "Delete :$i:$1" "$plist" >/dev/null 2>&1 || true
      /usr/libexec/PlistBuddy -c "Add :$i:$1 $2 $3" "$plist"
    done
    i=$((i + 1))
  done
  pkgbuild --root "$root" --component-plist "$plist" --install-location "$dest" \
    --identifier "$id" --version "$version" --scripts "$scripts" "$pkg" >/dev/null
  drop "$root"
}
scripts_common="$work/scripts-common"; scripts_au="$work/scripts-au"
mkdir -p "$scripts_common" "$scripts_au"
cp "$pkg_assets/installer/scripts-common/preinstall" "$scripts_common/"
cp "$pkg_assets/installer/scripts-common/preinstall" "$pkg_assets/installer/scripts-au/postinstall" "$scripts_au/"
chmod 755 "$scripts_common"/* "$scripts_au"/*

pkg_prefix="com.sattari.songboard.pkg"
package_bundle() {  # package_bundle <source bundle> <app|au|vst3> <install-dir> <scripts-dir>
  local src="$1" kind="$2" dest="$3" scripts="$4" b plist a
  mkdir -p "$work/stage-$kind"
  b="$work/stage-$kind/$(basename "$src")"; plist="$b/Contents/Info.plist"
  say "$kind: stage"
  # Never modify the build artefacts in place. cp -c shares the disk blocks (APFS).
  cp -cR "$src" "$b" 2>/dev/null || ditto "$src" "$b"
  /usr/bin/xattr -cr "$b"
  if [[ "$skip_build" == 0 && "$keep_build" == 0 ]]; then drop "$src"; fi
  # Embed libonnxruntime and replace the build machine's absolute rpath. It
  # ad-hoc signs what it rewrites, so it runs before the real signing pass.
  "$repo_root/scripts/selfcontain_onnx.sh" "$b"
  plist_default "$plist" LSMinimumSystemVersion string "$minos"
  plist_default "$plist" NSHumanReadableCopyright string "$copyright"
  [[ "$kind" != app ]] || plist_default "$plist" NSLocalNetworkUsageDescription string \
    "Songboard uses the local network to share tempo with Ableton Live and other Link apps, when you turn on Tempo link."
  [[ "$kind" != app ]] || plist_default "$plist" NSMicrophoneUsageDescription string \
    "Sattari Songboard records the audio inputs you add as channels (microphone, turntable or line in)."
  plutil -lint "$plist" >/dev/null
  "$repo_root/scripts/third_party_notices.sh" copy "$b/Contents/Resources/Licenses" \
    || die "could not copy every third-party licence text into $(basename "$b")"

  say "$kind: sign ($([[ "$dry_run" == 1 ]] && echo ad-hoc || echo "$sign_id"))"
  # Entitlements apply to a main executable only. A plug-in runs inside the
  # host's process with the host's entitlements, so the AU/VST3 get none.
  if [[ "$kind" == app ]]; then sign_bundle "$b" "$app_ent"; else sign_bundle "$b" ""; fi

  say "$kind: audit"
  audit_bundle "$b"
  if [[ "$kind" == app ]]; then
    [[ "$(/usr/libexec/PlistBuddy -c 'Print :NSMicrophoneUsageDescription' "$plist" 2>/dev/null)" != "" ]] \
      || afail "app has no NSMicrophoneUsageDescription"
  fi
  [[ "$audit_fail" == 0 ]] || die "bundle audit failed (see $audit)"
  if [[ "$kind" == app ]]; then
    EXPECTED_STEMDECK_APP_VERSION="$version" STEMDECK_EXPECT_MODELS="${onnx_models:-OFF}" \
      "$repo_root/scripts/validate_stemdeck_app_bundle.sh" "$b" >> "$audit"
  fi
  # The signed AU itself, loaded from the staged file (not an installed copy).
  if [[ "$kind" == au && "$skip_gates" == 0 ]]; then
    say "AU check"
    echo "### AU check (from the staged file, not installed)" >> "$audit"
    for a in $archs; do
      if [[ "$a" != "$(uname -m)" ]] && ! arch "-$a" /usr/bin/true 2>/dev/null; then
        echo "AU check $a: NOT RUN, this Mac cannot run $a" | tee -a "$audit"; continue
      fi
      CHECK_AU_ARCH="$a" "$repo_root/scripts/check_au_uninstalled.sh" "$b" > "$out/au-check-$a.txt" 2>&1 \
        || { tail -30 "$out/au-check-$a.txt" >&2; die "AU check failed for $a (see $out/au-check-$a.txt)"; }
      echo "AU check $a: passed" | tee -a "$audit"
    done
  fi
  if [[ "$dry_run" == 0 ]]; then
    ditto -c -k --sequesterRsrc --keepParent "$b" "$work/$kind.zip"
    notarize "$work/$kind.zip" "$kind"
    drop "$work/$kind.zip"
    xcrun stapler staple "$b"
    xcrun stapler validate "$b"
    if [[ "$kind" == app ]]; then spctl --assess --type execute --verbose=2 "$b" 2>&1 | tee -a "$audit"; fi
  fi
  say "$kind: component package"
  component_pkg "$b" "$dest" "$pkg_prefix.$kind" "$work/$kind.pkg" "$scripts"
  disk "$kind packaged"
}

# ── 4. The three bundles ───────────────────────────────────────────────────────
package_bundle "$src_vst3" vst3 /Library/Audio/Plug-Ins/VST3 "$scripts_common"
build_format Standalone "$src_app"
package_bundle "$src_app" app /Applications "$scripts_common"
build_format AU "$src_au"
package_bundle "$src_au" au /Library/Audio/Plug-Ins/Components "$scripts_au"
echo "bundle audit: PASS" | tee -a "$audit"

# ── 5. Installer package ───────────────────────────────────────────────────────
# What this release can do with the models it has, in plain words (installer, read me).
built_in=""
[[ "$ship_demucs$ship_scnet" == OFFOFF ]] || built_in="stem"
[[ "$ship_beat" != ON ]] || built_in="${built_in:+$built_in, }beat"
[[ "$ship_key" != ON ]]  || built_in="${built_in:+$built_in, }key"
model_words="  No AI models are built in, and nothing is downloaded."
[[ -z "$built_in" ]] || model_words="  AI models built in: $built_in. Nothing is downloaded."
if [[ "$ship_demucs$ship_scnet" == OFFOFF ]]; then
  model_words="$model_words
  Stem switches use a quick split, which is rough."
elif [[ "$ship_demucs" == OFF ]]; then
  model_words="$model_words
  AI stems need an Apple silicon Mac with macOS 14 or later. On other Macs, stem
  switches use a quick split, which is rough."
elif [[ "$ship_scnet" == OFF ]]; then
  model_words="$model_words
  Getting AI stems can take longer than the song itself."
else
  model_words="$model_words
  On Intel Macs and macOS 13, getting AI stems can take longer than the song itself."
fi
if [[ "$ship_beat" == OFF || "$ship_key" == OFF ]]; then
  basic="tempo, beats and key"
  [[ "$ship_beat" == OFF ]] || basic="key"
  [[ "$ship_key" == OFF ]] || basic="tempo and beats"
  model_words="$model_words
  Basic analysis, without AI, finds the $basic."
fi
model_line="$(tr '\n' ' ' <<<"$model_words" | sed -E 's/ +/ /g; s/^ //; s/ $//')"

say "pkg"
res="$work/resources"; mkdir -p "$res"
sed -e "s/__VERSION__/$version/g" -e "s/__MINOS__/$minos/g" -e "s/__MODELS__/$model_line/" "$pkg_assets/installer/welcome.html" > "$res/welcome.html"
cp "$pkg_assets/installer/conclusion.html" "$res/conclusion.html"
cp "$repo_root/LICENSE" "$res/license.txt"
host_archs="$(tr ' ' ',' <<<"$archs")"
cat > "$work/distribution.xml" <<EOF
<?xml version="1.0" encoding="utf-8"?>
<installer-gui-script minSpecVersion="2">
  <title>$product $version</title>
  <welcome file="welcome.html" mime-type="text/html"/>
  <license file="license.txt" mime-type="text/plain"/>
  <conclusion file="conclusion.html" mime-type="text/html"/>
  <options customize="allow" require-scripts="false" hostArchitectures="$host_archs" rootVolumeOnly="true"/>
  <domains enable_anywhere="false" enable_currentUserHome="false" enable_localSystem="true"/>
  <volume-check>
    <allowed-os-versions><os-version min="$minos"/></allowed-os-versions>
  </volume-check>
  <choices-outline>
    <line choice="app"/>
    <line choice="au"/>
    <line choice="vst3"/>
  </choices-outline>
  <choice id="app" title="$product app" description="The standalone app, in /Applications.">
    <pkg-ref id="$pkg_prefix.app"/>
  </choice>
  <choice id="au" title="Audio Unit plug-in" description="For Logic Pro, GarageBand and other AU hosts. /Library/Audio/Plug-Ins/Components.">
    <pkg-ref id="$pkg_prefix.au"/>
  </choice>
  <choice id="vst3" title="VST3 plug-in" description="For Ableton Live, Bitwig, Cubase, Reaper and other VST3 hosts. /Library/Audio/Plug-Ins/VST3.">
    <pkg-ref id="$pkg_prefix.vst3"/>
  </choice>
  <pkg-ref id="$pkg_prefix.app" version="$version" onConclusion="none">app.pkg</pkg-ref>
  <pkg-ref id="$pkg_prefix.au" version="$version" onConclusion="none">au.pkg</pkg-ref>
  <pkg-ref id="$pkg_prefix.vst3" version="$version" onConclusion="none">vst3.pkg</pkg-ref>
</installer-gui-script>
EOF
pkg_name="$file_stem-$version$suffix.pkg"
unsigned_pkg="$work/unsigned.pkg"
productbuild --distribution "$work/distribution.xml" --resources "$res" \
  --package-path "$work" "$unsigned_pkg" >/dev/null
for k in vst3 app au; do drop "$work/$k.pkg"; done
if [[ "$dry_run" == 1 ]]; then
  mv "$unsigned_pkg" "$out/$pkg_name"
else
  productsign --timestamp --sign "$SATTARI_DEV_INSTALLER_ID" "$unsigned_pkg" "$out/$pkg_name"
  drop "$unsigned_pkg"
  pkgutil --check-signature "$out/$pkg_name" | tee -a "$audit"
  notarize "$out/$pkg_name" pkg
  xcrun stapler staple "$out/$pkg_name"
  xcrun stapler validate "$out/$pkg_name"
  spctl --assess --type install --verbose=2 "$out/$pkg_name" 2>&1 | tee -a "$audit"
fi
{
  echo; echo "### $pkg_name payload"
  pkgutil --payload-files "$out/$pkg_name" 2>/dev/null | grep -E '\.(app|component|vst3)$' | sed 's/^/  /' || true
} >> "$audit"

# ── 6. Disk image ─────────────────────────────────────────────────────────────
say "dmg"
dmg_src="$work/dmg"; mkdir -p "$dmg_src"
cp -c "$out/$pkg_name" "$dmg_src/Install $product.pkg" 2>/dev/null \
  || cp "$out/$pkg_name" "$dmg_src/Install $product.pkg"
cat > "$dmg_src/Read Me.txt" <<EOF
$product $version
Perform your mix, then produce it.

INSTALL
  Open "Install $product.pkg". It installs, for all users:
    - $product.app            -> /Applications
    - $product.component (AU) -> /Library/Audio/Plug-Ins/Components
    - $product.vst3           -> /Library/Audio/Plug-Ins/VST3
  Choose "Customize" in the installer to leave any of them out.

NEEDS
  macOS $minos or later, Apple silicon or Intel.
$model_words

FIRST RUN
  macOS asks for microphone access the first time you add an audio input
  channel. Say OK to record it. Change it later in System Settings >
  Privacy & Security > Microphone.

OLDER "Sattari StemDeck" INSTALLS
  The installer replaces old-named copies in /Applications and
  /Library/Audio/Plug-Ins. Copies you put in your own ~/Applications or
  ~/Library/Audio/Plug-Ins are not touched: delete them by hand, or a DAW may
  list the plug-in twice.

UNINSTALL
  Drag $product.app to the Bin, and delete $product.component and
  $product.vst3 from /Library/Audio/Plug-Ins. Your projects and recordings
  are kept, and so are the settings and caches in ~/Library/Sattari and
  ~/Library/Sattari Audio.

LICENCE
  Free software under the GNU General Public License v3. Licence and
  third-party notices: $product.app/Contents/Resources/Licenses.
EOF
dmg_name="$file_stem-$version$suffix.dmg"
hdiutil create -quiet -volname "$product $version" -srcfolder "$dmg_src" \
  -fs HFS+ -format UDZO -imagekey zlib-level=9 -ov "$out/$dmg_name"
if [[ "$dry_run" == 0 ]]; then
  codesign --force --timestamp --sign "$sign_id" "$out/$dmg_name"
  notarize "$out/$dmg_name" dmg
  xcrun stapler staple "$out/$dmg_name"
  xcrun stapler validate "$out/$dmg_name"
  spctl --assess --type open --context context:primary-signature --verbose=2 "$out/$dmg_name" 2>&1 | tee -a "$audit"
fi
hdiutil verify -quiet "$out/$dmg_name"

(cd "$out" && shasum -a 256 "$pkg_name" "$dmg_name" > SHA256SUMS.txt)
disk "done"
{ echo; echo "### disk"; cat "$work/disk.txt"; echo "most at any moment: $(cat "$work/peak_mb") MB; least free on the disk: $(cat "$work/least_free_mb") MB"; } | tee -a "$audit"
{ echo; echo "### outputs"; (cd "$out" && ls -l "$pkg_name" "$dmg_name" && cat SHA256SUMS.txt) | sed 's/^/  /'; } >> "$audit"

if [[ "$dry_run" == 1 ]]; then
  echo
  echo "DRY RUN complete: $out"
  echo "Everything except Developer ID signing, notarization and stapling ran."
  echo "These files are ad-hoc signed and unsigned: DO NOT DISTRIBUTE."
else
  echo
  echo "Release ready: $out/$dmg_name"
fi
