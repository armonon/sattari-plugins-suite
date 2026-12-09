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
