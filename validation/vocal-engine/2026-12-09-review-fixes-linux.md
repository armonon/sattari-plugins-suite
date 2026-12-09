# Vocal Engine v0.3: review fixes, Linux evidence

Date: 2026-12-09. Branch `feature/vocal-rack`. Fixes for the findings in
`plugins/vocal-engine/REVIEW-v0.3.md`.

Machine: cloud VM, Linux 6.18 (Firecracker), 4 vCPU Intel Xeon 2.1 GHz, Release build, JUCE 8.0.12
from `third_party/JUCE`, built with `JUCE_DSP_ENABLE_SNAP_TO_ZERO=0`.

## Status

- IMPLEMENTATION VERIFIED: the render suite passes, 196 of 196 checks.
- PLUGIN VALIDATION VERIFIED for the **Linux VST3 only**: pluginval 1.0.4, strictness 10.
- LISTENING NOT VERIFIED: nobody has listened to it, in a DAW or anywhere else.
- Not run: auval, pluginval on macOS, any DAW or host matrix, real-hardware CPU measurements.

## Render suite (`VocalEngineRenderTest`)

`xvfb-run -a ./VocalEngineRenderTest_artefacts/Release/VocalEngineRenderTest`

Result: `ALL PASSED: 0 failure(s)`, 196 checks (85 when the review started). The new checks are in `tests/suite_state.inc`, `suite_dsp.inc`, `suite_assistant.inc`,
`suite_ui.inc` and `suite_merge.inc`. Highlights:

- Determinism:
  - 0 difference across blocks 1/7/31/32/33/511/2048 vs 512, at 44.1 and 96 kHz;
  - 0 difference with 155 off-grid rack automation events, random blocks of 1–700 samples (A1, A2).
- Real-time safety:
  - zero allocations (new, aligned new, malloc, calloc, realloc) in 600 callbacks of 1–256 samples;
  - the probe's self-test counts each hook (T1).
- NaN, Inf, -Inf and 1e30 input: the output stays finite and recovers to the clean level (B5).
- Clicks: none on a Bus filter or drive switch, a quality switch, a Layers bypass, a module
  swap or move, a preset, scene, A/B or undo (A4–A7).
- State:
  - v0.2 sessions survive save then load (B1);
  - one lock order, tested with 400 `prepareToPlay` calls racing restores (B3);
  - 300k-deep JSON or XML is refused without recursion (B4);
  - load-with-repair plus a report banner (S1);
  - undo restores the scene and A/B side (S2), sends only what differs inside gestures (S3),
    and every gesture is one step (S4);
  - host programs (S5);
  - no deadlock across 300 host-thread loads during 4685 knob drags.
- Editor:
  - closing it with Save open, mid-analysis, or with the Edit pop-up open (B2, U1, U2);
  - 368 controls with titles, keyboard focus, resizable 960×540 to 1920×1080 (U5, U6).
- pluginval regression: switches left at in-between raw values come back exactly on restore
  (0 of 40 wrong).
- Mono hosts:
  - mono→mono and mono→stereo match the stereo level (−17.3 dB);
  - peak −1.00 dBFS;
  - mono output identical at random block sizes.

The undo checks were changed during this work, and the changes are described here so they can
be reviewed:
- Gesture undo is now recorded when the gesture ends, on the message thread, and only when the
  value changed.
- A gesture that begins on the message thread first records any ended gesture still waiting.
  It uses a try-lock that never waits.
- In `suite_state.inc`, the off-thread gesture check now reads `canUndo()` on that thread.
  On the message thread `canUndo()` flushes first, so the Undo button stays current.
  What the check asserts did not change.
- Pins:
  - pinning opens the coalescing window for quick edits;
  - the first drag or arrow-key gesture after a pin is its own step;
  - unpinning is always its own step.

## pluginval

```
xvfb-run -a pluginval --strictness-level 10 --validate-in-process --timeout-ms 600000 \
  "SattariVocalEngine_artefacts/Release/VST3/Sattari Vocal Engine.vst3"
```

`SUCCESS`, exit code 0, 25 test groups including Editor, Open editor whilst processing, Plugin
state restoration, Automation, Parameter thread safety and Fuzz parameters (seed 0x5a953aa).
pluginval skips auval on Linux. The VST3 SDK validator was not configured.

Before the fix, "Plugin state restoration" failed six times ("Lead Solo not restored on
setStateInformation"). `restore()` compared snapped values, so boolean parameters left at raw
in-between values were not written back. It now compares raw normalised values.

## Benchmark (`--bench n`, one fresh process per configuration, 64-sample blocks)

| Config | p50 | p99 | max | Memory growth |
|---|---|---|---|---|
| 1 instance, 48 kHz | 10.8% | 289% | 514% | 12.9 MB (3.3 constructed + 9.5 prepared) |
| 1 instance, 96 kHz | 27.5% | ≥400%* | 3674% | 17.7 MB |
| 8 instances, 48 kHz | 95.5% | ≥400%* | 5990% | 86.6 MB |
| 8 instances, 96 kHz | 246.5% | ≥400%* | 28490% | 125.4 MB |

\* 400% is the meter's top bucket.

Control run on the same VM: the build from before the review fixes (`340a077` with the
snap-to-zero define) measures p50 11.5%, p99 308.5% (1 instance, 48 kHz). The fixed build measured
p50 11.5%, p99 313.3% in the same session. CPU steal during each run was 7 ticks.

So the fixes did not change CPU cost. These numbers are not a measure of a DAW machine. Whether
the p99 spikes come from the VM or are real needs a run on real hardware. Memory is resident-set
growth from `/proc/self/statm` and cannot be compared directly with the macOS footprint figure.

## Script tests

`python3 -m pytest -q scripts/tests`: 61 passed, 17 skipped, 2 failed. Both failures copy macOS
ONNX Runtime licence files from `third_party/onnxruntime-osx-universal2-1.22.0`, which is not in
this checkout. The same two files fail on `340a077` as well, with 4 failures there.

`scripts/gen_hub_manifest.py --check` passes: 53 branding entries, 52 Hub, 18 web, 14 CI, and
vocal-engine as the fifth flagship suite.

## Not verified

- Listening, in a DAW or offline by ear.
- Any host: Logic, Ableton, Reaper, FL Studio, Pro Tools (no AAX build).
- macOS: auval, pluginval on the AU and VST3, and the Apple Silicon bench.
- CPU on real hardware (see above).
- Screen-reader use. The suite checks titles, roles and focus, but nobody has used it with
  VoiceOver or NVDA.

## Second round (same day): the remaining code items

Render suite: **202 of 202** checks pass. pluginval 1.0.4 at strictness 10 on the Linux VST3:
`SUCCESS`, 25 test groups, editor tests included (seed 0x4438528).

### CPU spikes: cause found and fixed

- **The VM is not to blame.** A fixed workload on this VM has p99 1.4× its median; the plugin's was 27×.
- **Found by elimination.** With slots emptied one at a time (`VE_BENCH_EMPTY`), only emptying
  Layers removed the spikes: p99 275% → 26%.
- **Cause.** Temporary timing inside Layers pointed to VoxAnalyzer's YIN pitch detector. It
  computed the difference function as a direct sum of 4096 × 738 terms on every 256-sample hop:
  about 2 ms, landing in one callback out of four.
- **Fix: an opt-in fast path in the shared `SattariPitchDetector`.**
  - Same quantity: FFT autocorrelation plus prefix sums of energy.
  - The 2N real transform is done as two half-size complex FFTs.
  - Layers and Lock opt in through `VoxAnalyzer::Config::fastPitch`. Every other user of the core
    keeps the direct sum.
  - The core contracts still pass: VoxAnalyzer, PitchDetector, Live Pitch, PSOLA, VoxSynth.
- **Agreement.** Over 360 frames at 44.1, 48 and 96 kHz, voicing differs 0 times and the worst
  pitch difference is 0.002 cents (render-suite check). One analysis takes 138 µs instead of
  1675 µs.
- **What remains at p99 is Auto Pitch's Live engine (`LivePitchTracker`).** Lock and Layers'
  harmony tracker both use it, and it is frozen with Auto Pitch (`validation/ENGINE_FREEZE_VERDICT.md`).
  Changing it is an owner decision.

| Config (64-sample blocks) | p50 | p99 | max | Memory growth |
|---|---|---|---|---|
| 1 instance, 48 kHz | 10.5% (was 10.8%) | **51%** (was 289%) | 166% (was 514%) | 16.5 MB |
| 1 instance, 96 kHz | 34% | 176% (was ≥400%*) | 791% (was 3674%) | 21.6 MB |
| 8 instances, 48 kHz | 104% | ≥400%* | 1368% (was 5990%) | 117.7 MB |
| 8 instances, 96 kHz | 280% | ≥400%* | 5345% | 159.5 MB |

\* 400% is the meter's top bucket.

Memory is up about 3.6 MB per instance because the Layers sends are now delayed through the slot
latency budgets (below).

### Other fixes

- **The audio thread no longer calls `triggerAsyncUpdate()`.**
  - Latency changes, quality switches and requests to prepare a unit set an atomic flag.
  - A 30 Hz message-thread timer turns that flag into the update.
  - A new check switches quality on an audio thread and confirms the host's latency changes
    (99 → 171 samples).
- **Gestures from any thread go through a lock-free ordered queue.**
  - Each group of gestures that ended together is its own undo step: 3 host-thread gestures in a
    row are 3 steps in order, and an XY pair is 1.
  - Ends queued before a host state load are discarded, so they are not replayed onto the loaded
    session.
- **Quick Actions.**
  - Each of the 20 is applied to Clean Rap, and the resolved settings must move the way its
    description says.
  - Result: 20 of 20, with no changes needed to any action.
- **Layers sends follow slot latencies.**
  - With Layers → Face → Space, the returns start at sample 5121 and the dry signal at 5080.
  - With the alignment turned off in a mutation run, the same check fails: returns at 3598, about
    31 ms early.
- **`PluginProcessor.cpp` is split** into `PluginProcessor.cpp` (1490 lines), `PluginHistory.cpp` (271)
  and `PluginState.cpp` (364). The functions moved unchanged.

### Still not verified

- Listening, in a DAW or offline by ear.
- Any DAW host.
- auval and pluginval on macOS.
- Real-hardware CPU.
- Use with a screen reader.

Licensing (root `LICENSE` GPLv3 vs the plugin's AGPLv3, and SPDX headers in `core/`) is an
owner and legal decision that `LICENSING.md` keeps open on purpose. It has not been changed here.
