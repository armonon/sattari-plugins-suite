#!/bin/bash
# Build the recovered internal candidate from its complete vendored source tree.
# Output stays outside the checkout and never installs into a host's plugin folder.
set -euo pipefail
repo_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build_dir="${1:?Usage: build_autopitch_recovery.sh NEW-BUILD-DIRECTORY [JOBS]}"
jobs="${2:-3}"
cmake -S "$repo_dir/plugins/auto-pitch" -B "$build_dir" -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_DEPLOYMENT_TARGET=13.3 \
  '-DCMAKE_OSX_ARCHITECTURES=arm64;x86_64' \
  -DSATTARI_COPY_PLUGINS_AFTER_BUILD=OFF -DJUCE_COPY_PLUGIN_AFTER_BUILD=OFF \
  -DSATTARI_AUTOPITCH_ENABLE_ARA=ON \
  -DSATTARI_USE_ONNX=ON -DSATTARI_REQUIRE_ONNX=ON \
  -DONNXRUNTIME_ROOT="$repo_dir/third_party/onnxruntime-1.22.0" \
  -DSATTARI_AUTOPITCH_PRINT_ENGINE=RUBBERBAND \
  -DSATTARI_USE_SIGNALSMITH=OFF -DSATTARI_USE_ELASTIQUE=OFF \
  -DSATTARI_AUTOPITCH_ALLOCATION_AUDIT=ON \
  -DBUILD_TESTING=ON
cmake --build "$build_dir" --parallel "$jobs" --target \
  SattariAutoPitch_AU SattariAutoPitch_VST3 \
  AutoPitchCoreContract AutoPitchNoHarm AutoPitchARAContract \
  AutoPitchCallbackScheduleContract AutoPitchResamplerPhaseContract AutoPitchResamplerContinuityContract \
  AutoPitchLiveTargetStereoContract AutoPitchLiveGuidedStereoContract AutoPitchStereoGuidanceContract \
  AutoPitchRecoveryStateContract AutoPitchAllocationContract AutoPitchClassifierResetContract \
  AutoPitchRubberBandGuidanceResetContract AutoPitchResamplerCapacityContract AutoPitchRationalSearchContract \
  AutoPitchRubberBandSourceAlignmentContract AutoPitchRubberBandPolarityContract \
  AutoPitchExtremeWrapContinuityContract AutoPitchFractionalGrainContract AutoPitchSupportedPitchContract \
  AutoPitchLiveYinContract \
  AutoPitchLiveLinkedStereoContract AutoPitchYinDifferenceContract AutoPitchNeuralConsumptionContract \
  AutoPitchFormantControlsContract AutoPitchPopupControlsContract \
  AutoPitchLivePitchReacquisitionContract AutoPitchStudioReacquisitionContract AutoPitchNearestEnabledContract \
  AutoPitchTransposeAnalysisContract AutoPitchVocalEvaluation
