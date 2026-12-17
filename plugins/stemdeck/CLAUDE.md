# Sattari StemDeck — working notes for a focused session

You're working on **StemDeck in isolation**. It's a DJ-style multi-deck remix
plugin/app (AU + VST3 + Standalone), plugin code `Sd01`, under
`plugins/stemdeck/src`, **app-first** direction. The rest of the Sattari suite is
not your concern here unless you touch `core/`.

For product direction — what StemDeck *is*, the capture-intent architecture, the
build order — read the repo-root `CLAUDE.md`. This file is about building and
working in this plugin.

## Where you are

An ordinary clone of `github.com/armonon/sattari-plugins-suite`, branch `unified`.

`third_party/JUCE` and `third_party/rubberband` are **real checkouts** in this
tree, not symlinks. JUCE must be **8.0.12** (see `/BUILD.md`). `ninja` and
`pluginval` are required and not preinstalled.

## Build & validate (per-plugin — fast, no need to build the whole suite)

```bash
cmake -S plugins/stemdeck -B build/stemdeck -G Ninja -DCMAKE_BUILD_TYPE=Release -DSATTARI_USE_ONNX=ON
```

```bash
cmake --build build/stemdeck -j
```

**`-DSATTARI_USE_ONNX=ON` is not optional if you want AI Split.** The flag
defaults to **OFF** (`cmake/SattariOnnx.cmake`), so a plain configure silently
prints *"neural runtime disabled — using Demucs CLI + RTSS/DSP fallbacks"* and
compiles the whole on-device neural stack out, even though
`models/neural-model.onnx` and the vendored runtime are both sitting in the tree.
Confirm you got it with:

```
-- StemDeck: on-device neural separation ENABLED (.../third_party/onnxruntime-osx-universal2-*/lib/libonnxruntime.dylib)
```

It must resolve to the **vendored** universal2 runtime in `third_party/`, not
`/opt/homebrew`. Homebrew's build is arm64-only with a macOS 26 floor, so it can
neither go universal nor ship. If `third_party/onnxruntime-osx-universal2-*` is
missing, run `scripts/fetch_onnxruntime.sh` (it is gitignored — a 68 MB dylib
does not belong in git). Trade-off: an ONNX-enabled build raises the deployment
floor to **macOS 13.3**; without it the floor stays 10.13.

Add `-DSATTARI_UNIVERSAL=OFF` for fast host-arch-only iteration.

Machine gate (AU `aumu/Sd01/Satr`, VST3 pluginval@5, and codesign):

```bash
scripts/validate_plugin.sh build/stemdeck/SattariStemDeck_artefacts/Release aumu Sd01 Satr
```

**Standalone codesign quirk:** before validating, re-sign the `.app` with
`codesign --force --deep -s - "<...>/Standalone/Sattari StemDeck.app"` — JUCE's
build-time ad-hoc seal fails `codesign --deep --strict` until re-signed.

## The test targets that matter

All are `EXCLUDE_FROM_ALL`; build by name. These four are the load-bearing gates:

| Target | What it proves |
|---|---|
| `StemDeckReplayHash` | **THE GATE.** Replaying the captured event stream is sample-identical to the live pass. Also probes shutdown with neural refinement in flight. |
| `StemDeckLoadLatency` | Time-to-playable stays under the 200 ms bound (see below). |
| `StemDeckArchitectureContract` | Architecture / beat-sync / key-lock / render contract. |
| `StemDeckLayout` | The layout constraint solver: header items never overlap, the stem waveform keeps its floor. Pure geometry, runs in ms. |

`StemDeckStemPrint` (prints add back up to the recording, stretched prints keep
time, a plug-in hosted on a stem is in its print and one that cannot be opened is named), `StemDeckBlocks` (the wording) and `StemDeckBlocksArrange` (the Arrange screen
end to end, through `StemDeckEditorRender ... arranger 0 blocks-arrange`) guard the
Blocks surfaces. Drive long takes with `setNonRealtime (true)`, or disk streaming
falls behind and you measure the harness. `_ArrangementStems.cpp` and
`_BlocksArrange.cpp` are desktop only; the phone app shares the other arranger files,
so those must not call into them.

`StemDeckBlocks_{blocks,channel,mixer}_{1280,1024}` do the same for Perform, the
channel page and the mixer: two generated grooves with a known tempo and key, then
the readouts, beat counter, crossfader and levels are checked against the processor.
They wait for analysis to finish; a fixed delay only tested how busy the Mac was.

**Read a channel's analysis through `getDeckAnalysis()`,** never
`getLoadedAudio()->analysis`. The latter is the load-time answer, which is blank
until analysis lands and is never updated by the neural pass; the audio plays from
the refined one. The beat lines, warp markers and arranger tempo all read the wrong
one until 2026-12-10, so beat lines could be missing or disagree with the sound.

**The master output is delayed by the limiter's lookahead** (`MasterLimiter.h`,
since 2026-12-11): 119 samples at 44.1 kHz, 127 at 48 kHz, plus any master-chain
plug-in latency (`getMasterOutputDelaySamples()`), reported through
`getLatencySamples()`. A test that compares `processBlock` output with a reference
must shift by `p.getLatencySamples()`. The recorded master file is NOT shifted: the
processor drops the first `delay` samples of a take, and after the stop the audio
thread records the next `delay` samples (the take's tail), so it lines up with the
channel files. `stopMasterRecording` waits a few ms for that when callbacks run on
another thread; called from the thread that drives `processBlock`, it writes the
limiter's held samples and silence for what a master plug-in held. The headphone cue
is held back to the master's timing (`CueDelay.h`), so a cue output is late by the
same amount. `StemDeckMasterAlignment` checks both. Below the
ceiling the limiter passes audio bit for bit. `LoudnessMeter.h` holds the one
BS.1770-4 analyser that the live meter (`LiveLoudnessMeter`), exports and tests all
use; `StemDeckLoudnessTest` checks it against the EBU Tech 3341/3342 cases.

`StemDeckEditorRender` is the visual gate — it renders the whole perform window
offline to a PNG, which is the only practical way to see layout regressions:

```bash
./build/stemdeck/StemDeckEditorRender out.png 1680 1050 4 0 0 1
```

Args are `[out] [W] [H] [channels] [addInput+MIDI] [tab 0-4] [loadWav]`. **Render
at 1280x800 as well as 1680x1050** — the narrow case is where layout breaks, and
it is where the two bugs fixed in the layout overhaul were found.

## Current state (truth-labeled — keep it honest)

Builds, `StemDeckReplayHash` / `StemDeckLoadLatency` / `StemDeckArchitectureContract`
/ `StemDeckLayout` pass. **NOT sale-ready:** no real-song/DAW listening, not
notarized. The packaging plumbing is proven; the hard DSP is not.

Measured, not asserted (`StemDeckLoadLatency`, synthetic material):

```
 30 s track   playable  8 ms   refined  70 ms
120 s track   playable 14 ms   refined 248 ms
300 s track   playable 32 ms   refined 617 ms
```

That is the load-latency problem solved: decks return playable on the DSP result
and neural refinement hot-swaps in later via `refineAnalysisAsync`. **Caveat that
matters:** every number above is from synthetic test signals. Nothing here has
been measured on real, full-length material.

## UI: how layout works now

`resized()` used to be ~750 lines of sequential `removeFromLeft/Bottom(<literal>)`.
That silently produced two bugs, both reproducible with `StemDeckEditorRender` at
1280x800: header items **overlapped** (fixed widths summing to 1528px in a 1232px
bar — `removeFromRight` clamps rather than reporting failure), and the stem
waveform was starved to ~67px by ~311px of fixed-height chrome below it.

`src/LayoutStack.h` replaces that with a constraint solver. Each row/column
declares `min`, `preferred`, `grow` and `priority`; the solver hands out leftover
space by `grow`, shrinks **lowest priority first** when space is tight, and sheds
whole items rather than ever overlapping them. A shed item gets an empty
rectangle, which the existing `if (r.isEmpty()) return;` convention already
handles.

Rules when touching layout:

- **Do not add bare pixel literals.** Use `stemdeck::tokens::gap*` and declare
  intent through `priority`.
- **The waveform has a floor** (`kWaveFloor`) and the highest priority. Chrome
  yields to it, never the reverse — it is the Tier-1 differentiator.
- **Hit targets belong to the layout pass.** `layoutDeckHeaderChips()` computes
  the badge / BPM / key rectangles. They used to be assigned inside `paint()`,
  so clicks between a resize and the next paint used stale geometry. Do not move
  geometry back into `paint()`.
- The arranger timeline (`ArrangementRecorderView`) follows the same rule:
  `layoutTimeline()` in `MainPluginEditor_ArrangementPaint.cpp` computes every
  rectangle and hit target (lane buttons, tool rail, inspector, scrollbar) and
  runs from `resized()` and at the top of `paint()`; the `paint*` helpers only
  draw. `paint()` used to be one 1,285-line function that assigned hit targets
  while drawing, so lanes paged off-screen kept live buttons over the lanes
  that replaced them. Verify arranger changes with the render tool's
  `arranger` surface (args 8-10, e.g. `... 2 0 0 1 arranger 1 session-take-extend`)
  at 1280x800 and 2200x1200 (the inspector appears only at 1320 px and wider).
- A row that asks for a large `preferred` squeezes its siblings even on a roomy
  window. If a row should merely *expand into* spare space, set
  `preferred == min` and give it `grow`.

**Colours:** `stemdeck::tokens` (`src/DesignTokens.h`, mirroring
`docs/reference/tokens.css`) is the single source of truth. `stemdeck::palette`
is a deprecated alias namespace kept only for the `using namespace` blocks inside
`StemDeckLookAndFeel.h`; do not name it in new code.

## The real work (big open items) — with file pointers

1. **Sale-grade time/pitch engine** — `src/TimePitchEngine.cpp`, `src/WarpEngine.cpp`,
   `src/BeatSyncEngine.cpp`. Currently a granular key-lock backend; not DAW-validated.
   Rubber Band is available via `sattari_enable_rubberband()` (already linked —
   GPLv3, see `/LICENSING.md`).
2. **Beat decoding — DONE, real-music certification open.**
   `NeuralBeatEngine.cpp` feeds model activations into `BeatGridDecoder`, a
   probabilistic tempo-state/Viterbi path that remains continuous through quiet
   intros and breakdowns and follows gradual tempo drift. The 22.05 kHz path also
   has a 6th-order Butterworth anti-alias pre-filter. Synthetic decoder contracts
   pass; the licensed real-song corpus remains a release gate.
3. **Separation cancellation — DONE.** `NeuralStemEngine::separate()` and the
   streaming variant accept a cancellation probe, active ONNX `Session::Run`
   calls are terminated, and `StemProvider::shutdown()` joins the work before
   teardown continues. `StemDeckStemCancelSmoke` also covers reuse after cancel.
4. **Plugin-host audio routing** — DONE via `src/HostGraph.{h,cpp}`: per-chain
   `AudioProcessorGraph` (deck/mic/master), async off-thread load, series FX rack,
   RT-safe `processChain` (try-lock, no alloc on the audio thread). Scanning is
   **Sattari-only** by design (third-party VST3s crash the host mid-scan).
   **Open caveat:** some Sattari guest plugins (Echo, Space) crash in their OWN
   editor's `resized()` when hosted — a bug in the guest, not here.
5. **Beatgrid / downbeat detection** — implemented in `src/TrackAnalysis.cpp`
   (multiband spectral-flux onset envelope, autocorrelation tempo, Ellis-2007 DP
   beat tracker, variable-tempo curve, bar-phase downbeat/meter). Not DAW-validated
   on real songs, and there is still no user-editable beatgrid UI.
6. **Notarized installer / onboarding** — packaging via
   `scripts/package_stemdeck_app_alpha.sh`.

## Where processor code lives

`MainPluginProcessor` is one class split by concern across translation units, so
no file has to be read whole to change one feature:

| File | Holds |
|---|---|
| `MainPluginProcessor.cpp` | constructor/destructor, channel list, latency compensation, parameter layout, `prepareToPlay`, `processBlock`, limiter |
| `_Events.cpp` | `applyEvent`, mute/solo, the APVTS <-> event table, `*Dispatched` helpers (the capture/replay surface) |
| `_Loading.cpp` | decode, deck/stem/pad loads, library preview, AI stems, `refineAnalysisAsync` |
| `_Transport.cpp` | arrangement playback, MIDI/sampler, slip, automix, seek, hot cues, markers, loops, tap tempo |
| `_Recording.cpp` | master/deck recording and deck path/playhead accessors |
| `_Analysis.cpp` | analysis getters, key, beat sync, beat-grid and warp-marker editing, stem readiness |
| `_State.cpp` | plugin hosting, get/setStateInformation, performance scenes, capture state, musical scenes |
| `_Session.cpp` | the session clip grid |

Helpers shared between them live in `MainPluginProcessorInternal.h`
(`stemdeck::processor_detail`). Helpers used by one file stay in that file's
anonymous namespace.

## Shared core you can reuse (don't reinvent these)

- `core/include/sattari_audio_core/SattariPitchDetector.h` — shared monophonic pitch
  detector + MIDI↔Hz helpers (`midiToHz`, `hzToMidi`, `nearestMidiNote`,
  `snapHzToSemitone`, `foldToOctaveNear`) + scale-snap (`ScaleId`, `snapMidiToScale`).
  `TrackAnalysis.cpp` still has its own `midiNoteToFrequency`; replace with `sattari::dsp::midiToHz`.
- `SattariEnvelopeFollower.h` — `process` (rising peak) + `processFalling` (GR smoothing).
- `SattariHostTransport.h` — `sattari::host::read(*this)` returns `{bpm, ppqPosition,
  isPlaying, hasHostBpm, hasPpq}`. **Drop-in:** replace `if (auto* ph = getPlayHead()) ...`
  blocks with `const auto t = sattari::host::read (*this);`. `MainPluginProcessor.cpp`
  and `TransportSync.cpp` are the two remaining sites.
- `SattariRealtime.h` — `AtomicSnapshot` (lock-free audio→UI publish) + `ScratchBuffer`.
- `SattariKeyNet.h` — `detectTTA()` runs 12 rotated forward passes over a 90-float
  feature and averages the softmaxes (+2.7 exact). Cheap: microseconds, not a
  reason for slow loads.
- `SattariLookAndFeel`, `SattariPresetManager`, `SattariBranding`, `SattariAudioCore.h`
  (harmonic engine: `KeySignature`, `HarmonicWheelCode`).

## Hard rules

- Go through `sattari_add_plugin()` (StemDeck already does). Don't hand-roll `juce_add_plugin`.
- **No allocation/locks/IO on the audio thread**; publish meter/analysis to the UI via `AtomicSnapshot`.
- **Teardown must not block the host.** A `ThreadPool` job that never calls
  `shouldExit()` is not interruptible, and `removeAllJobs(true, -1)` will wait for
  it forever. Any long-running job must poll, and any child process must be
  killable. This is not theoretical — it shipped as a potential 45-minute host
  freeze on quit.
- Suite is **GPLv3** (`/LICENSING.md`).
- Nothing is "sale-ready" until rebuilt + pluginval'd **and** DAW-listened.
- **Do not claim "verified" from synthetic test signals.** Say which material a
  number came from.
