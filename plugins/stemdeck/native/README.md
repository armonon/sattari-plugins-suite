# Native progressive four-stem engine

This is the shared SCNet Core ML engine used by the main JUCE StemDeck provider.
The Swift feasibility app and validation tools in `tools/scnet_native` compile
these same sources. There is no Python inference process or remote service.

Scope: local DJ tracks, with drums, bass, music and vocals published together.
The model uses 7.8-second windows and commits the first 3.9 seconds after one
prediction; the rest prepares progressively. A two-second import target is a
performance goal, not an established guarantee on every iPhone.

## Setup

Requirements: full Xcode, an Apple silicon Mac
(the engine runs on macOS 14+ or iOS 17+; older and Intel Macs use ONNX), CMake 3.28+, the
repository's JUCE and Rubber Band dependencies. Fetch the pinned portable model:

```sh
python3 plugins/stemdeck/native/fetch_model.py
```

The fetcher verifies the v0.1.2 archive size and SHA256 before extraction into
`plugins/stemdeck/native/Models/scnet_coreml.mlpackage`. An existing package is
preserved, not silently replaced. Weights are a local build dependency. MIT
notices for SCNet and the Demixr conversion live in `Licenses/` and are bundled.

Core ML is enabled by default in the mobile target. `NativeStems.cmake` compiles
the package for the destination platform and embeds `scnet_coreml.mlmodelc` and
license notices in the app. A model compiled for macOS cannot be used on iOS.

```sh
bash scripts/build-stemdeck-ios.sh device
bash scripts/build-stemdeck-ios.sh simulator
```

Those commands produce unsigned development builds. Signing, device installation
and physical performance qualification are separate. To build playback/imported
stems without inference, set `STEMDECK_IOS_COREML=OFF`. The legacy ONNX option is
independent and is not needed by this engine.

For a Mac build of the actual mobile product:

```sh
DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer cmake \
  -S plugins/stemdeck/mobile -B build/mobile-preview -G Ninja \
  -DSTEMDECK_MOBILE_DESKTOP_PREVIEW=ON -DSTEMDECK_MOBILE_COREML=ON \
  -DSTEMDECK_MOBILE_ONNX=OFF -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=14.0
cmake --build build/mobile-preview --target StemDeckNativeMobile_Standalone StemDeckNativeCoreML -j2
```

On desktop, `SATTARI_STEMDECK_COREML_MODEL` can point to a compiled model directory
for diagnostics. The normal app discovers its bundled model. iOS uses the bundle.

## Ownership and timing

- `AppleStemEngine` owns one warmed separator. Its Swift C ABI accepts plain C
  scalars, opaque handles and synchronous callbacks; no generated Objective-C
  interface is required.
- `SCNetSeparationJob` keeps each track's decode state, cached model window,
  immutable region files and export position separate. The provider's one worker
  steps jobs cooperatively; ordinary progression uses one prediction, a cold seek
  uses at most two. Forward seeks still decode the needed source prefix, so long
  compressed-track seek latency needs measurement.
- `StemWindowSource` keeps a bounded rolling buffer and a raw seek spool. This
  supports backward cues while the decoded WAV is still open. Output is stereo
  44.1 kHz; provider playheads are converted from the original source sample rate.
- A region callback occurs only after all four float WAVs close. Normalized
  positive triangular overlap-add preserves the sequential engine's output.
  The final region may contain up to 7.8 seconds; other regions contain 3.9.
- The provider copies a bounded set of regions into immutable shared PCM. The
  audio callback only reads ready audio. A missing region buffers all four stems
  on one clock; explicit Original mode is separate. The worker refills upcoming
  regions from disk before playback reaches them, retaining the interpolation
  footprint and six seconds of forward coverage where available. Normal jobs
  retain at most four PCM regions; consumers sharing a track can retain up to
  twelve regions for their different playheads.
- Completed caches require source/model fingerprints, exact four-stem audio
  validation and individual file integrity hashes. Staging directories are new
  and provider-owned; incomplete results are never advertised as complete.
  Restoring a saved session checks existing caches on the worker without starting
  separation on a miss. Completed four-file playback publishes as one set and
  retains the performer's stem mix and explicit Original-mode choices.
- Per-consumer cancellation preserves other consumers of the same track.
  Global engine cancellation uses a generation counter so a newly started job
  cannot revive a cancelled older job. Shutdown joins workers before destruction.

No decode, model inference, FFT, file access or model creation belongs on the
audio render callback. Core ML prediction itself is not interrupted mid-call;
cancellation is checked at safe boundaries. Input is limited to mono/stereo,
30 minutes. Admission budgets approximately 3.53 MB per source second plus a
512 MiB margin for decoded audio, the seek spool, full stems and region files.
Completed provider caches discard duplicate input/region copies. Raw float
exports retain model levels, including possible peaks above 0 dBFS.

Prepared stems feed the actual per-stem gain, mute, filter and space-send paths.
Where desktop plug-in hosting is compiled, hosted stem effects also process the
isolated PCM; clean pre-fader capture remains dry. The old real-time DSP splitter
is bypassed for this prepared audio. Progressive and completed-file playback use
the same sinc interpolation and wait for their complete read footprint, including
across chunk boundaries and after distant disk-cache seeks.

Key lock with isolated stem effects currently uses the coherent granular path,
as independent per-stem pitch does. The existing Rubber Band instance stretches
one stereo sum; ordinary mixed playback can still use it, but isolated effects
cannot use that summed output. A multichannel stretch implementation and listening
qualification remain future work. Passing the routing tests does not establish
equal sound quality between these two paths at demanding tempo/pitch settings.

## Validation

No-inference shared-source gate:

```sh
zsh tools/scnet_native/run_checks.sh
```

This checks DFT/normalization/reconstruction, exact decode parity, mono handling,
forward/backward reads at 44.1/48 kHz, bounded decoded prefixes, spool cleanup and
tiny/exact-window EOF. These checks passed on the development Mac. Swift sources
and bridge also passed warnings-as-errors typechecks for macOS arm64 and iOS17
arm64. These results are not device performance measurements.

Opt-in real-model gate through the actual main provider (supply a local song of
at least 21 seconds; it crops 20-second fixtures into its own temporary folder):

```sh
SATTARI_STEMDECK_COREML_MODEL="$PWD/build/mobile-preview/native-model-macOS/scnet_coreml.mlmodelc" \
  build/mobile-preview/StemDeckNativeCoreML /absolute/path/to/music.wav
```

The gate exercises cooperative tracks, priority/backward seeking, shared consumers,
cancellation/retry, 48/96 kHz source clocks, four-lane shared PCM, final float WAVs,
content reuse across source paths, source changes retaining size/mtime, and cache
payload corruption/regeneration. It prints measured first-region timing and
checks delivered PCM against final exports. It is intentionally excluded from
ordinary CTest because it loads the real model. Set
`SATTARI_STEMDECK_KEEP_COREML_TEST=1` to retain its isolated test artifacts.

On 2026-11-05 the actual main-provider gate passed all assertions and printed
`NATIVE_COREML_PROVIDER_PASS`. This includes exact-duration 48/96 kHz fixtures,
bit-for-bit agreement between delivered regions and completed exports,
cancellation/retry, coalesced consumers, content reuse, stale-source rejection and
regeneration after cache-payload corruption. Renderer contracts additionally cover
prepared-stem effects, coherent key-locked isolated routing and buffered disk seeks.

Final Mac standalone runs with real music and the actual hardware callback passed
four-stem playback, mute and zero-gain silence, late seek/resume and completed-cache
handoff. On the M3 test Mac, the uncached track took 0.874 seconds after import,
following 10 seconds of engine warmup. Its validated cache took 0.659 seconds after
import on a fresh application launch. Both clean runs reported zero device xruns
and zero callback deadline overruns. These are individual 96-second fixture runs,
not universal latency guarantees. See `docs/iphone/qa-native-coreml-2026-11-05.txt`
at the repository root for exact conditions, memory measurements and limitations.

The user selected Mac-only runtime testing. No physical-iPhone performance or
runtime success is claimed. Earlier Stem Lab M3 measurements remain historical
feasibility evidence in `tools/scnet_native/README.txt`, separate from the main
product and from any future iPhone qualification.

## Opt-in hardware playback probe — Mac and iPhone

`STEMDECK_MOBILE_NATIVE_QA` defaults to `OFF`. When enabled, the probe still runs
only with an explicit `--stem-qa` launch argument. Normal launches are unchanged.
It wraps the real `AudioProcessorPlayer` hardware callback, uses the main
processor/provider, and does not restore a saved session or run a synthetic
render loop. Use a real music fixture of at least eight seconds in Documents.
No fixture, existing session, imported stems or previous result file is deleted.

For a previously configured Mac mobile-preview build:

```sh
cmake -S plugins/stemdeck/mobile -B build/mobile-preview \
  -DSTEMDECK_MOBILE_NATIVE_QA=ON
cmake --build build/mobile-preview --target StemDeckNativeMobile_Standalone -j2
build/mobile-preview/StemDeckNativeMobile_artefacts/Release/Standalone/StemDeck.app/Contents/MacOS/StemDeck \
  --stem-qa stemdeck-native-qa.wav --stem-qa-delay-ms 10000
```

The source argument is relative to the app's Documents directory. On Mac this
normally means `~/Documents/stemdeck-native-qa.wav`. Launch with delay `0` for an
immediate import; the default is `0`, and accepted delays are clamped to
0–10000 ms. The timer delays import without blocking the UI. A fixed delay is
not proof that model warming finished before the drop. Repeat the same fixture
to exercise validated cache reuse; check `first_four_from_cache` before comparing
inference timing. A cached run also exercises the late seek on completed files.

For an unsigned iPhone build containing the optional probe:

```sh
STEMDECK_IOS_NATIVE_QA=ON bash scripts/build-stemdeck-ios.sh device
```

Future device qualification requires signing/provisioning, placing the fixture
in that app's Documents container, and launching through Xcode with these scheme
arguments:

```text
--stem-qa stemdeck-native-qa.wav --stem-qa-delay-ms 10000
```

These iPhone instructions describe a future run; they were not executed as a
physical-device runtime test in the current Mac-only validation.

Each run writes a unique `Documents/stemdeck-native-qa-<timestamp>-<id>.json`,
updated during the run. The log prints `STEMDECK_NATIVE_QA_RESULT` with its path
and finishes with `STEMDECK_NATIVE_QA PASS` or `FAIL`. Reports include separate
launch-to-four-stems and import-to-four-stems times, cache versus progressive
readiness, buffering/resume, completed-cache publication, phase output meters,
non-finite samples, hardware callback timing/deadline overruns, device xruns and
sampled physical memory footprint. Readiness is polled every 50 ms; footprint
sampling is not an instantaneous memory high-water mark. Functional PASS does
not imply zero xruns: inspect those metrics separately. This probes digital
hardware-callback output, not acoustic roundtrip latency or perceptual separation
quality. Avoid concurrent builds/inference when collecting performance evidence.
