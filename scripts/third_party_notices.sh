#!/usr/bin/env bash
# Third-party licence texts for a Songboard bundle, from packaging/songboard/notices.txt.
#
#   scripts/third_party_notices.sh check                 sources exist, none unlisted
#   scripts/third_party_notices.sh copy   <Licenses dir> copy them, plus an index
#   scripts/third_party_notices.sh verify <Licenses dir> every one is there, unchanged
#
# NOTICES_PARTS: space-separated parts in this build, from: onnx demucs scnet beat
# (default: all). Exits 1 and names each problem.
set -euo pipefail
repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
list="${NOTICES_LIST:-$repo_root/packaging/songboard/notices.txt}"
mode="${1:-}"; dest="${2:-}"
parts=" ${NOTICES_PARTS-onnx demucs scnet beat} "
bad=0
problem() { echo "NOTICE PROBLEM: $*" >&2; bad=1; }
trim() { sed -E 's/^[[:space:]]+//; s/[[:space:]]+$//' <<<"$1"; }

case "$mode" in
  check) ;;
  copy|verify) [[ -n "$dest" ]] || { echo "usage: $0 $mode <Licenses dir>" >&2; exit 2; } ;;
  *) sed -n '2,10p' "$0"; exit 2 ;;
esac
[[ -s "$list" ]] || { echo "NOTICE PROBLEM: missing $list" >&2; exit 1; }

index="Licence texts in this folder, for the software Sattari Songboard includes:"
known=""; skipped=()
while IFS='|' read -r when name src; do
  when="$(trim "$when")"; name="$(trim "${name:-}")"; src="$(trim "${src:-}")"
  case "$when" in
    ''|\#*) continue ;;
    skip) [[ -d "$repo_root/$name" ]] || problem "skipped folder no longer exists: $name"
          skipped+=("$repo_root/$name"); continue ;;
    always|onnx|demucs|scnet|beat) ;;
    *) problem "unknown 'when' in $list: $when"; continue ;;
  esac
  [[ -n "$name" && -n "$src" ]] || { problem "incomplete line for '$name'"; continue; }
  if [[ "$src" == *'*'* ]]; then   # the only pattern: a versioned folder, newest wins
    path="$(compgen -G "$repo_root/$src" | sort -V | tail -1 || true)"
  else
    path="$repo_root/$src"
  fi
  known="$known$path"$'\n'
  [[ "$when" == always || "$parts" == *" $when "* ]] || continue
  if [[ -z "$path" || ! -s "$path" ]]; then problem "$name: source is missing or empty ($src)"; continue; fi
  index="$index"$'\n'"  $name"
  case "$mode" in
    copy)   mkdir -p "$dest"; cp "$path" "$dest/$name" ;;
    verify) cmp -s "$path" "$dest/$name" || problem "$name is missing from the bundle or differs from $src" ;;
  esac
done < "$list"

# A licence file in JUCE or Rubber Band that the list does not know about.
while IFS= read -r f; do
  grep -qxF "$f" <<<"$known" && continue
  ok=0
  for s in ${skipped[@]+"${skipped[@]}"}; do [[ "$f" == "$s"* ]] && ok=1; done
  [[ "$ok" == 1 ]] || problem "new licence file, not in notices.txt: ${f#$repo_root/}"
done < <(find "$repo_root/third_party/JUCE/modules" "$repo_root/third_party/rubberband/src" \
           -type f \( -iname '*licen*' -o -iname 'COPYING*' -o -iname 'NOTICE*' \) | sort)

if [[ "$mode" == copy ]]; then
  printf '%s\n\nThe app itself is under Songboard-LICENSE.txt (GNU GPL version 3).\n' "$index" > "$dest/00-INDEX.txt"
fi
[[ "$mode" != verify || -s "$dest/00-INDEX.txt" ]] || problem "00-INDEX.txt is missing from the bundle"
exit "$bad"
