# Native audio-engine sweep — 2026-09-12

Scope: the desktop StemDeck engine and existing four-zone master dock. This is
targeted hardening of the current engine, not a claim that every audio path has
been rewritten or that real-world performance is certified.

## Changes

- Device input is copied from the input bus, before aliased output buses are
  cleared. Mono input is explicitly duplicated for the stereo processing path;
  output-only storage is never mistaken for microphone audio.
- Recording with legacy microphone monitoring disabled no longer enables that
  microphone in the speaker mix. The raw safety take still records.
- Silent microphone capture uses main-output dimensions, not main plus cue output.
- Input rendering respects destination capacity. Input peak reporting now
  measures the processed EQ/filter/gain output rather than the unprocessed input.
- Master RMS works with mono as well as stereo host output configurations.
- EQ dB-to-linear conversion is cached per band. Stationary controls avoid three
  exponential conversions per stereo sample, per EQ instance. The original tone
  transfer function and parameter ranges are preserved and regression-tested.
- Channel crossfader-side state is atomic: live rendering and project saving no
  longer race over a plain enum.
- Sandbox results are validated for matching dimensions and finite samples
  before replacing any dry audio. Invalid and old-size results are always freed,
  preventing retained result slots after buffer-size changes.
- Helper restart/stop protects shared-memory lifetime locally, including restarts
  that bypass HostGraph's graph lock. The audio callback only try-locks; contention
  returns the unmodified dry buffer. A two-thread regression exercises this path.

No parameter IDs, stem index ordering, or project schema were changed.

## Automated evidence

Universal Release build, ONNX enabled, test-profile LTO disabled:

```
cmake --build build/performance-continuity-release --target StemDeckContractSuite SattariStemDeck_Standalone -j 3
ctest --test-dir build/performance-continuity-release --output-on-failure -L contract -j 2
```

All **39/39 contracts passed**, zero failures; final test execution 58.44 seconds
after the helper-lifetime fix (the earlier full run took 28.63 seconds).
This used an existing build directory rebuilt for the changes, not a clean-machine
or fresh-cache validation. Tests ran natively on Apple Silicon; building a universal
binary does not constitute an Intel runtime test.

| Area | Evidence |
| --- | --- |
| Live playback / channel churn | RT safety: 3,000 blocks, 36,913 concurrent channel add/removes, zero detected C++ allocations, silent blocks, or non-finite output; separate channel-dropout contract passed |
| Input routing / recording | New processor-level mono/stale-output and monitor-off/raw-take regressions passed in ChannelIdentity |
| EQ / master / stem FX | Independent original-EQ reference matches through control changes/clamps; input meter, mono/stereo RMS, monitor utilities and stem-delay alignment pass |
| Seeking / loading / replacement | KeyLock, TrackDeckBody, Resampler and LoadLatency contracts pass; generated 30/120/300-second fixtures playable in 9.4/7.8/6.5 ms in the final run |
| Capture / recovery | Capture, IntentClock, RecordingHealth, MidiCapture and EventStream pass; forced-exit WAV checkpoint and simulated reconnect covered |
| Arrange / replay / export | ArrangementEditing, ReplayHash, Renderer, Export, Session and related contracts pass |
| Plugin hosting | Architecture contract includes simulated helper crash, concurrent restart contention, valid output, mismatched dimensions, and non-finite result rejection; PDC passes |
| Neural paths | Beat/key inference smoke and separation cancellation/reuse contracts ran successfully with models; these are not real-music accuracy benchmarks |
| UI | Layout contract passes; master-dock visual/visibility checks are described in UI_FEATURE_PRESERVATION.md |

The RT allocation detector intercepts C++ new/new[], not every possible allocator,
driver, system call, or third-party plugin. Synthetic load timings are not a promise
for arbitrary media or storage devices.

## Remaining engineering and listening gates

- The helper bridge still consumes the newest available result with dry fallback;
  fixed-latency, sequence-aligned wet/dry recovery needs a dedicated redesign and
  real-plugin timing tests. Fault containment is improved, not sample-exact helper
  scheduling certification.
- Rapid master/channel gain, mute and routing changes still need a shared smoothing
  policy tested against editable replay/export. Do not silently change live-only
  smoothing and thereby make rendered sets disagree with the performance.
- Hosts delivering blocks larger than preparation still encounter defensive bypass
  or silence in some components. A full-engine chunk adapter needs MIDI, capture,
  plugin-latency and automation boundary tests before it can safely replace this.
- Stem contribution meters remain estimates; true summed stem-bus telemetry and
  microphone/instrument separation are not delivered by this pass.
- Hardware listening: built-in speakers, chosen interface/headphones, cue routing,
  rapid seeking, monitor toggles, and a long recorded set. Do not infer audibility
  from a passing software test or a visible meter.
- Real third-party plugin crash/recovery, Intel runtime, clean-machine install,
  AU/VST3 host validation, and notarized distribution remain release gates.

## Installable build

- Built `build/stemdeck` standalone with ONNX and product LTO enabled, preserving
  both arm64 and x86_64 architectures. No warnings reported in the final build log.
- Version 0.5.0 was staged at `build/stemdeck-install.EbBTVk/Sattari StemDeck.app`
  and subsequently moved to the installed path below.
- Bundled ONNX Runtime 1.22.0, removed the source-folder runtime search path, and
  passed strict deep code-signature and app-bundle validation. This is an ad-hoc
  signed local build, not a notarized distribution release.
- Neural model files already installed under the user's Library are preserved;
  this does not bundle another copy of the large model weights into the app.
- Staged executable SHA-256:
  `d69be8dd60a05b3b34ab5004102f15151837db747bbe0a7238b85dbd5f2f4825`.
- Logs and surface renders: `build/audio-engine-review-2026-09-12/`.

**Installed and launched after the user confirmed the app was closed:**
`/Users/lillypad/Applications/Sattari StemDeck.app`.
The installed executable matches the validated SHA-256 above, strict deep signature
verification passed after installation, and process 90041 was observed running from
that exact installed path. Audibility and a real musical session remain unverified.

Previous app preserved at:
`/Users/lillypad/Applications/StemDeck Backups/pre-engine-update.nwq79I/Sattari StemDeck.app`.
The unrelated root-owned `/Applications` copy was not changed.
