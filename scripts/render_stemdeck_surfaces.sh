#!/usr/bin/env bash
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build_dir="${1:-${repo_root}/build/stemdeck-overhaul}"
output_dir="${2:-${repo_root}/build/stemdeck-surfaces}"

# The JUCE File contract intentionally rejects ambiguous relative paths in debug
# builds. Make caller-provided paths absolute so the render gate stays assertion-
# free whether it is launched from the repo root or CI's working directory.
if [[ "${build_dir}" != /* ]]; then build_dir="${repo_root}/${build_dir}"; fi
if [[ "${output_dir}" != /* ]]; then output_dir="${repo_root}/${output_dir}"; fi

cmake --build "${build_dir}" --target StemDeckEditorRender -j "${CMAKE_BUILD_PARALLEL_LEVEL:-8}"
mkdir -p "${output_dir}"

renderer="${build_dir}/StemDeckEditorRender"
for surface in decks library mixer arranger performance; do
  "${renderer}" "${output_dir}/${surface}.png" 1680 1050 4 0 0 1 "${surface}"
done
# The Blocks board at the laptop size, the minimum window, and a wide display.
# Each run also clicks real stem blocks and checks the processor followed.
"${renderer}" "${output_dir}/blocks-laptop.png"  1280 800 4 0 0 1 performance 0 blocks
"${renderer}" "${output_dir}/blocks-small.png"   1024 630 4 0 0 1 performance 0 blocks
"${renderer}" "${output_dir}/blocks-wide.png"    2200 1200 4 0 0 1 performance 0 blocks
# The channel page behind "More", and the mixer, with two tracks of known tempo and key.
for size in "1280 800" "1024 630" "2200 1200"; do
  read -r w h <<< "${size}"
  "${renderer}" "${output_dir}/channel-${w}.png" "${w}" "${h}" 4 0 0 1 performance 0 channel
  "${renderer}" "${output_dir}/mixer-${w}.png"   "${w}" "${h}" 4 0 0 1 mixer 0 mixer
done
# The Arrange screen from a performed take. Each run plays the stems back against the
# performance and presses the screen's own buttons; it exits non-zero if either is off.
"${renderer}" "${output_dir}/arrange-laptop.png" 1280 800 4 0 0 1 arranger 0 blocks-arrange
"${renderer}" "${output_dir}/arrange-small.png"  1024 630 4 0 0 1 arranger 0 blocks-arrange
"${renderer}" "${output_dir}/arrange-wide.png"   2200 1200 4 0 0 1 arranger 0 blocks-arrange
# Channel tools, the Master page and the Tools page. Each run presses real controls.
for size in "1280 800" "1024 630" "2200 1200"; do
  read -r w h <<< "${size}"
  "${renderer}" "${output_dir}/channel-tools-${w}.png" "${w}" "${h}" 4 0 0 1 performance 0 detail
  "${renderer}" "${output_dir}/master-${w}.png"        "${w}" "${h}" 4 0 0 1 performance 0 master-dock
  "${renderer}" "${output_dir}/tools-${w}.png"         "${w}" "${h}" 4 0 0 1 performance 0 master-output
done
"${renderer}" "${output_dir}/master-dock-recording.png" 1680 1050 4 0 0 1 performance 1 master-dock

# Source editors are a separate performance workflow from DJ decks. Gate the
# focused INPUT, TONE and FX states at the smallest supported working size so
# their tabs and safety controls cannot silently disappear or overlap.
"${renderer}" "${output_dir}/focused-source.png"      1180 760 1 1 0 0 performance 0 focus-source
"${renderer}" "${output_dir}/focused-source-tone.png" 1180 760 1 1 0 0 performance 0 focus-source-tone
"${renderer}" "${output_dir}/focused-source-fx.png"   1180 760 1 1 0 0 performance 0 focus-source-fx

echo "Rendered primary surfaces to ${output_dir}"
