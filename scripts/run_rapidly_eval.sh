#!/bin/bash
# Isolated macOS evaluation. Does not download, license, install or modify the app.
# Obtain the vendor SDK separately; its demo output is audibly watermarked.
# Usage: bash scripts/run_rapidly_eval.sh SDK_DIRECTORY INPUT_AUDIO [SECONDS=120]
set -euo pipefail
if [[ $# -lt 2 || $# -gt 3 ]]; then
    echo 'Usage: run_rapidly_eval.sh SDK_DIRECTORY INPUT_AUDIO [SECONDS=120]' >&2
    exit 2
fi
sdk_dir="$(cd "$1" && pwd)"
input_audio="$2"
duration="${3:-120}"
script_dir="$(cd "$(dirname "$0")" && pwd)"
model="$sdk_dir/models/music-stem-separation-96ms.v1.1.rapidly"
library="$sdk_dir/bin/macos/libRapidlyEngine.dylib"
[[ -f "$input_audio" && -f "$model" && -f "$library" ]]
command -v ffmpeg >/dev/null
command -v clang++ >/dev/null
command -v node >/dev/null
result_dir="$(mktemp -d /tmp/stemdeck-rapidly-run.XXXXXX)"
echo "Watermarked evaluation only. Results: $result_dir"
clang++ -std=c++17 -O2 -Wall -Wextra -Werror "$script_dir/rapidly_eval.cpp" \
    -I "$sdk_dir/include" -L "$sdk_dir/bin/macos" -lRapidlyEngine \
    "-Wl,-rpath,$sdk_dir/bin/macos" -o "$result_dir/rapidly_eval"
# Decode at most 30 seconds; the load test loops this bounded source in memory.
ffmpeg -v error -i "$input_audio" -t 30 -ar 48000 -ac 2 -f f32le "$result_dir/input.f32"
shasum -a 256 "$model" "$library" "$result_dir/input.f32" > "$result_dir/checksums.txt"
git -C "$sdk_dir" rev-parse HEAD > "$result_dir/sdk-revision.txt"
uname -a > "$result_dir/machine.txt"
uptime >> "$result_dir/machine.txt"
sysctl -n hw.model hw.memsize >> "$result_dir/machine.txt"
# Run sequentially to avoid contaminating the paced test with render workloads.
"$result_dir/rapidly_eval" "$model" "$result_dir/input.f32" "$result_dir/single.json" 8 1 256 0 -1 0
"$result_dir/rapidly_eval" "$model" "$result_dir/input.f32" "$result_dir/dual-paced.json" "$duration" 2 256 1 -1 1
for spec in 'mix:-1' 'no-drums:-2' 'drums:3' 'muted:-3'; do
    name="${spec%:*}"
    bus="${spec#*:}"
    "$result_dir/rapidly_eval" "$model" "$result_dir/input.f32" "$result_dir/$name.json" \
        8 1 256 0 "$bus" 0 "$result_dir/$name.f32"
    ffmpeg -v error -f f32le -ar 48000 -ac 2 -i "$result_dir/$name.f32" \
        -c:a pcm_f32le "$result_dir/$name-watermarked.wav"
done
node "$script_dir/check_rapidly_eval.mjs" "$result_dir"
echo "Done. No production engine changes. Reports and watermarked audio: $result_dir"
