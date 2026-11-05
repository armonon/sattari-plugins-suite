StemDeck isolated model due-diligence probes
==========================================

These tools qualify graph behavior before engine integration. They are not
an audio separator, an iPhone benchmark, a musical-quality evaluator or an
application feature. They do not alter the bundled StemDeck model. Use only
the pinned, inspected artifacts described in the evidence manifest.

Canonical repository: /Users/lillypad/Projects/StemDeck-iPhone
Decision: docs/iphone/research/instant-stems-deep-decision-2026-11-05.txt
Evidence: docs/iphone/research/model-measurements-2026-11-04/
Artifact URLs/checksums: evidence directory's artifacts.json.

Requirements
------------
macOS Apple Silicon; Apple Swift/C++ toolchain; Python3 standard library;
the existing repository ORT1.24.2 XCFramework. No pip/npm dependencies, model
training, remote audio service or Python pickle deserialization is needed.
Do not infer iOS compatibility from these macOS probe builds. The tested
compiled MLModelC archive is a macOS artifact; an iOS build must compile the
corresponding MLPackage for its target and repeat all validation.

Build from the canonical repository
-----------------------------------
Run each command individually. Binaries can be placed in a scratch directory;
none belongs in the application bundle as a result of this audit.

mkdir -p /tmp/stemdeck-model-diligence-2026-11-04

clang++ -std=c++17 -O2 -Wall -Wextra tools/stem_model_audit/onnx_probe.cpp \
  -I third_party/onnxruntime-ios-1.24.2/Headers \
  -F third_party/onnxruntime-ios-1.24.2/onnxruntime.xcframework/macos-arm64_x86_64 \
  -framework onnxruntime -framework Foundation -framework CoreML -framework Accelerate \
  -o /tmp/stemdeck-model-diligence-2026-11-04/onnx-probe

clang++ -std=c++17 -O2 -Wall -Wextra tools/stem_model_audit/spleeter_four_probe.cpp \
  -I third_party/onnxruntime-ios-1.24.2/Headers \
  -F third_party/onnxruntime-ios-1.24.2/onnxruntime.xcframework/macos-arm64_x86_64 \
  -framework onnxruntime -framework Foundation -framework CoreML -framework Accelerate \
  -o /tmp/stemdeck-model-diligence-2026-11-04/spleeter-four-probe

swiftc -O -target arm64-apple-macos14.0 tools/stem_model_audit/coreml_probe.swift \
  -o /tmp/stemdeck-model-diligence-2026-11-04/coreml-probe

Artifacts and placement
-----------------------
Download from the exact pinned URLs in artifacts.json, calculate SHA256, and
compare to that manifest before opening a model. In this investigation all
downloaded artifact hashes matched the published release/HuggingFace hashes.
A hash authenticates bytes relative to that record, not their asserted
relationship to an original checkpoint or comprehensive training-data rights.

Expected scratch files:
  scnet_cpu.onnx
  scnet_coreml_macos.mlmodelc.zip
  coreml-macos/scnet_coreml.mlmodelc/  (safely extracted archive)
  spleeter/{vocals,drums,bass,other}.onnx
  spleeter/bundle.json               (copy evidence's spleeter-bundle.json)

Reject absolute paths, parent traversals and symlinks when extracting the ZIP;
the audited archive was extracted with an uncompressed-size cap of300MiB.
The12.9MB audiojs model was downloaded/hashed for source inspection, but was
NOT inferred. No official original PyTorch checkpoint was downloaded here.

Do not run probes concurrently. Keep disk/memory headroom and inspect stderr
and complete/guard fields after each run. A zero/few-millisecond metadata
process can escape the250ms RSS sampler; its RSS is not a memory benchmark.

Bounded examples
----------------
python3 tools/stem_model_audit/run_bounded.py \
  --label scnet-coreml --artifact /tmp/stemdeck-model-diligence-2026-11-04/scnet_coreml_macos.mlmodelc.zip \
  --output /tmp/scnet-coreml.json --seconds 45 --rss-mib 1536 -- \
  /tmp/stemdeck-model-diligence-2026-11-04/coreml-probe \
  /tmp/stemdeck-model-diligence-2026-11-04/coreml-macos/scnet_coreml.mlmodelc 3 cpuAndGPU

python3 tools/stem_model_audit/run_bounded.py \
  --label scnet-onnx --artifact /tmp/stemdeck-model-diligence-2026-11-04/scnet_cpu.onnx \
  --output /tmp/scnet-onnx.json --seconds 45 --rss-mib 1536 -- \
  /tmp/stemdeck-model-diligence-2026-11-04/onnx-probe \
  /tmp/stemdeck-model-diligence-2026-11-04/scnet_cpu.onnx 3 - 2

python3 tools/stem_model_audit/run_bounded.py \
  --label spleeter-four --artifact /tmp/stemdeck-model-diligence-2026-11-04/spleeter/bundle.json \
  --output /tmp/spleeter-four.json --seconds 45 --rss-mib 1024 -- \
  /tmp/stemdeck-model-diligence-2026-11-04/spleeter-four-probe \
  /tmp/stemdeck-model-diligence-2026-11-04/spleeter 3

Input/output contracts
----------------------
SCNet demixr conversion: spectra [1,4,2049,338] -> [1,4,4,2049,338];
343980 sample/7.8s context; source order drums,bass,other,vocals. Native
CoreML accepts/emitsFP16; ONNX accepts/emitsFP32. Actual CoreML output strides
include padding (352 elements per338-element time row). The Swift validator
and canonical dump respect strides. Never pass these spectra directly to
the audio engine or treat the graph as a waveform model.

Spleeter: four separate models; input/output x/y [2,num_splits,512,1024].
Run with num_splits=1. The two channels are batch-like, not two sources.
Output is a nonnegative estimate requiring source-ratio masks, mixture phase,
frequency extension and reconstruction. Approximately11kHz learned band;
512-frame coverage is not a guarantee of512 valid streaming hops.

onnx_probe: MODEL PASSES [SHAPE_OVERRIDE_OR_DASH] [THREADS]. PASSES0 inspects
metadata only;1–8 runs; threads1–4 (default2). ORT CPU, sequential execution,
one inter-op thread, all graph optimizations, spinning disabled.
Optional environment variables, checked by presence:
  STEM_AUDIT_NONNEGATIVE=1: abs of seeded input, for magnitude graphs.
  STEM_AUDIT_ROUND_INPUT_F16=1: round input toFP16 then widen toFP32 for parity.
  STEM_AUDIT_DUMP=/absolute/path: first-pass single-output float32 raw dump.
  STEM_AUDIT_PROFILE=/absolute/prefix: ORT profiling (changes timing).
Do not use generic random inputs to certify a model's actual sound quality.

coreml_probe: COMPILED_MODEL_DIRECTORY PASSES [cpuAndGPU|cpuOnly|all].
cpuAndGPU excludes the ANE. A requested setting is not subgraph placement
evidence. SupportsFP16/FP32 tensors; exposes shape/stride metadata. Dump has
the same meaning as ONNX but is canonical float32 even forFP16 output.

spleeter_four_probe: MODEL_DIRECTORY PASSES. Loads all four sessions once;
two intra-op threads each, sequential calls. Keeps all four results resident
through their validation. This measures all-four graph acquisition, not
four complete stems. No model is loaded separately for each deck.

Numerical comparison
--------------------
For comparable inputs, set STEM_AUDIT_ROUND_INPUT_F16=1 on the ONNX capture
and STEM_AUDIT_DUMP on both separate one-pass bounded invocations. Outputs
should each contain44,323,968 bytes. Then:

python3 tools/stem_model_audit/compare_outputs.py \
  /tmp/stemdeck-model-diligence-2026-11-04/onnx-output.f32 \
  /tmp/stemdeck-model-diligence-2026-11-04/coreml-output.f32 \
  --values-per-source 2770248 --output /tmp/scnet-parity.json

This compares one synthetic input between two conversions; it does not
validate their shared implementation or original-framework waveform parity.
RelativeL2/cosine results are not source-separation SDR. No fixed pass threshold
is assumed. Raw dumps stay in scratch storage, not git. Dump allocations
increase RSS and are outside the primary timing but inside process memory.

Timing and guard semantics
--------------------------
load/session_ms measures native model or ORT session construction. run_ms
measures prediction/Run return. materialize_ms separately touches CPU-visible
CoreML output. Finite/RMS scans and output dumps are outside prediction time.
The worker's total wall_seconds includes those scans, logs, sampler delay and
cleanup. Earlier native3-pass runs used slower NSNumber scans between calls;
the final8-pass burst used faster typed stride-aware scans. Use that burst to
avoid cherry-picking the earliest warm timings.

The runner records hash, command, CPU/OS/RAM, swap, disk, parsed JSON events,
raw JSONL and stderr. It stops on wall limit, sampled childRSS limit or free
disk below512MiB. SIGINT/TERM/HUP request orderly child termination, with
3-second grace before kill/reap. Spawn/monitor failure reports incomplete.
The RSS guard is soft; it can overshoot between samples and excludes GPU/ML
service allocations. It is not a hard sandbox. Pass a direct probe executable,
not a shell or process tree: only the direct child is monitored/terminated.
Inspect native errors even when complete=true; cpuOnly SCNet emitted BNNS
compilation diagnostics before completing finite output. Prefixed native
console text can be recovered by the final parser; raw logs remain preserved.

Validation performed
--------------------
All three probes built; actual model runs completed with finite output;
canonical export comparison completed. Inert-child runner checks passed for
timeout/reaping, prefixed JSON, repeatedSIGTERM/SIGHUP cleanup, nonfinite limit
rejection and missing executable. No app/audio tests are claimed by this tool.
