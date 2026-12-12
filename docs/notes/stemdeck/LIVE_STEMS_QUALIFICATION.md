# Live stems: implementation and qualification

Status: **experimental, not djay/Neural Mix parity, not release-qualified**.
Automatic full-song preparation remains the default, with no user selection
required. `SATTARI_STEMDECK_LIVE_STEMS=1` enables the development preview path.
Do not enable it for a live show based on the synthetic tests below.

## Implemented

- Four immutable, shared preview windows instead of copying four full-song
  buffers on every inference callback. The inference input and final WAV
  accumulators still scale with song duration; total separation RAM is NOT bounded.
- Source-position coverage checks. Missing preview regions retain the original
  mix only at unity/boost-only settings. If a component is cut, missing coverage
  silences the deck rather than bringing the cut component back.
- Original-plus-stem-correction mixing: unity preserves the original exactly,
  drum gain removes/adds the drum estimate, and the reconstruction residual is
  assigned to Music so all-stem mute does not leave residual audio.
- Short publication/coverage-edge fades. Cancellation/failure retains the bounded
  preview windows and stem cuts; replacing the track clears its previous state.
- Playhead changes reprioritize the next unprocessed inference window.
- Same-source decks receive progressive notifications from their shared job.
- Completed cache activation preserves the performer's stem-gain choices.
- Non-finite and malformed model output is rejected before publication.
- Full preparation resamples non-44.1-kHz sources to the model's 44.1-kHz rate
  and back to the exact original length. Progressive preview currently requires
  44.1 kHz; other rates use full preparation.
- Accurate preparation percentage and explicit preview/original-region status.
- Opt-in `SATTARI_STEMDECK_NEURAL_COREML=mlprogram` qualification path using
  MLProgram, static inputs and low-precision GPU accumulation disabled. This is
  not enabled by default or represented as proven acceleration.

## Evidence

`StemDeckStemFx` includes deterministic tests for unity reconstruction, drum
reduction, all-stem mute, unprepared-position fallback, full-mix mute, key-lock
unity and fade boundaries. It passed alongside `StemDeckAutoStemLoad` and
`StemDeckArchitectureContract` during implementation.

The opt-in actual-model integration is:

```sh
SATTARI_STEMDECK_LIVE_STEMS=1 build/release-today-2026-09-18/StemDeckLoadLatency --live-stems
```

On the loaded Apple M3/24-GB machine, a generated 30-second fixture produced:

- First playable preview: **42,585.7 ms**.
- Preview master peak: **0.20678**, finite and nonzero.
- Completed stems and preserved drum mute: **115,133 ms**.
- Functional result: `LIVE_STEMS_OK`. **Performance qualification: failed.**

These are observed end-to-end times, not isolated model benchmarks or musical
quality measurements. The machine had heavy unrelated load. The one-second
smoke result from the earlier pass must not be extrapolated to a multi-deck set.

The final default-path regression run passed all three targeted contracts
(Architecture, StemFx, AutoStemLoad). The real-model 48-kHz input smoke also
passed, preserving its one-second duration and producing finite stem RMS values.
The MLProgram experiment was stopped after more than four minutes still in
model compilation; a sampled stack confirmed CoreML/Espresso compilation, not
audio playback. Accelerated inference speed and sound therefore remain unproven.
The final universal Release standalone rebuilt successfully, passed the
ONNX/model/helper/signature app-bundle validator, and passed its own
`StemDeckAutoStemLoad` CTest (3.56 seconds). The full release suite was not rerun.

## What still blocks the requested instant experience

1. A qualified low-latency model/runtime. Measure cold first-window time, worst
   window time, CPU/RAM and sustained throughput on realistic music, with two
   decks, before enabling live preview by default.
2. Multi-deck fair scheduling: currently one song occupies the serial separator.
3. Proper overlapping-window reconstruction and seek-history caching. With stem
   cuts active, boundaries and unprepared seeks now fade to silence instead of
   restoring muted material. This is a safety fix, not seamless show-safe playback.
4. Progressive independent stem pitch, stem FX routing and exact editable replay
   still need qualification. Printed live recordings remain the safety reference.
5. Hardware soak, musical artifact listening, and accelerated-vs-CPU comparison.

Apple hardware execution requires supported graph operations, not just a UI
toggle: [ONNX Runtime CoreML documentation](https://onnxruntime.ai/docs/execution-providers/CoreML-ExecutionProvider.html).
The MLProgram test reported 29 supported partitions (1177 of 1538 nodes), with
unsupported large tensor dimensions left outside CoreML. Partition counts alone
are not proof of speed or correct sound.

For a commercial route, AudioShake offers an on-device real-time separation
[SDK](https://www.audioshake.ai/products/sdk) and identifies djay Pro as an
[integration](https://www.audioshake.ai/audioshake-partners-integrations-api-sdk-stems-transcription).
An evaluation/license would require the user's approval and vendor access; none
has been requested or purchased. An open-source route requires model selection,
license review, Apple-hardware export/optimization, and the same musical and
multi-deck qualification—not just reusing the current slow model behind new UI.

No model license purchase, remote audio upload, deployment, commit, push or
replacement of the installed Applications copy was performed in this pass.

## Release-hardening follow-up, 2026-09-23

Rebuilt the complete contract target and standalone. All **41 contract tests**
passed together in 68.33 seconds. New StemFx checks cover missing-region drum mute,
all-stem mute (with and without key lock), unity fallback and coverage-edge leakage.
The updated universal app passed model/helper/dependency/signature validation.
This supersedes the earlier targeted-only contract evidence, not the failed
live-model throughput qualification. No faster neural model was introduced.
