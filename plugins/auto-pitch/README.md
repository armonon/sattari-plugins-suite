# Sattari Auto Pitch

Flagship automatic tuning plugin for AU, VST3, and Standalone on macOS.

## Current product

Auto Pitch has two intentionally distinct audio paths:

- **Monophonic vocal correction:** YIN detection by default, optional conservative
  YIN/CREPE fusion, per-note scale targeting, vibrato/flex controls, formant control,
  editable pitch classes, MIDI note targeting, reference tuning, generated
  vibrato, and Natural, Classic, Modern Rap, Robot, and Big Harmony styles.
- **Polyphonic tonal correction:** a phase-vocoder path for sustained instruments
  and well-separated chords, with High Tracking, Tonal Focus, Scale Lock,
  polyphonic harmony, and whole-source Transpose to Key.
- **Four-voice vocal harmony:** Intelligent chord-aware, diatonic Interval, or
  four-note MIDI planning rendered from the untouched vocal through continuous
  waveform-locked voices. Each singer has enable/solo, role, interval/octave,
  level, pan, delay, detune, and vibrato. Global lead/harmony balance, voice-only
  audition, glide, pitch/timing humanize, low/high cuts, and a feed-forward stereo
  choir stage provide depth/rate/width control without feedback. Generated H1-H4
  note objects are shown as read-only layers in the Edit timeline.

The musical target can come from a manual key (major/minor/chromatic, church
modes, harmonic/melodic minor, pentatonics, or blues), held MIDI notes, live
AutoKey, the cross-plugin Song Key bus, an offline Key Map that follows
modulations across a track, or captured note objects in the Edit timeline.
The UI reports which source and detector are actually active rather than hiding
fallback behavior.

## Workflow

- **Basic:** choose the sound source, effective key/mode, and correction feel.
  The quality-locked Studio engine avoids the experimental PSOLA path. The
  large key control always shows whether Manual,
  AutoKey, Key Map, or Song Key is authoritative.
- **Pro:** tune detector/engine behaviour, reference pitch, MIDI targets,
  formants, Flex-Tune, humanize, throat, vibrato, polyphonic scale lock, and the
  modulation-aware Key Map scanner.
- **Harmony:** arrange and audition four audible singers, choose chord/scale/MIDI
  note sourcing, and shape the stereo choir without leaving Auto Pitch.
- **Edit:** arm Capture, play the song, then drag captured note objects vertically
  to retarget them or right-click to bypass individual corrections. Edits persist
  in the host session and are applied by transport time; active harmony notes are
  visible alongside the lead objects.

Factory starting points cover natural correction, hard/vintage tuning, modern
rap, robot, MIDI-directed tuning, graph editing, generated natural vibrato,
Extreme monitoring, waveform-locked Ultra monitoring, a two-part Pop Stack,
four-part Wide Choir, and MIDI Choir.

See [`docs/auto-pitch-parity.md`](../../docs/auto-pitch-parity.md) for the
feature-by-feature implementation and remaining external SDK gates.

## Engines and measured baseline

- **Studio HQ:** Rubber Band R3/Finer with its short vocal window, the
  quality-locked monophonic path. R3 is explicitly selected; the former build
  silently used the default R2 engine. The short window materially improves
  fast correction timing while retaining R3's non-percussive vocal quality.

The integrated Studio path reports 3,173 samples at 48 kHz (66.10 ms) and
3,038 at 44.1 kHz (68.89 ms). This replaces the older 2,885-sample RC3 report:
6 ms of FIFO headroom passes the short underrun checks, but the 120-minute
48 kHz soak reproduces FIFO underruns after about 81 minutes of audio. This
remains a release blocker; see the linked release evidence. Unqualified engine rates
are resampled internally to 48/96 kHz. The fresh synthetic rate/block and
moving-vibrato checks pass; noise-correlation delay is within 0.78 ms of the
host report across the tested 32/44.1/48/88.2/96 kHz rates and 64-1024 buffers.
These checks do not establish CPU or audible DAW qualification at every point.
R3/Finer remains a print-quality engine; use Live for monitoring.

Correction enable and host bypass use 10 ms transitions. Host bypass maintains
the delayed dry path, incoming MIDI targets/releases, and the running engine,
so re-engagement cannot replay a stale pipeline. It therefore does not save
the engine's processing cost. Studio timing under Transpose to Key remains an
open qualification item; FIFO safety alone does not approve transpose timing.

Adaptive 128-sample ratio interpolation keeps note-transition timing within
5.3 ms across 64–1024-sample host buffers without taxing stationary notes. The
experimental legacy PSOLA path remains serialized for old-session compatibility
but is not selectable. Live Mode now offers three explicit, fully prepared paths
instead of hiding latency/quality/range tradeoffs:

- **Extreme (FAST):** 224 samples / 4.67 ms total processing latency at 48 kHz,
  including the persistent 128-sample scheduler. The following historical
  accuracy figures describe the isolated engine and require fresh qualification
  for each final plugin build. Its
  causal pitch-synchronous renderer reuses only completed waveform cycles,
  correlates epochs, crossfades cycle updates, and anti-aliases upward shifts.
  It measures 1.97-cent mean / 6.04-cent max error across 40 detune cases from
  E2 through C5,
  0.19% corrected-tone THD and 0.11% alias proxy. A dual-range causal detector
  reaches voiced state in 24 ms and a useful >=50-cent correction in 28 ms on
  the clean-onset contract while preserving the 70 Hz full-range detector.
- **Ultra Quality C3+:** 699 samples / 14.56 ms total processing latency at 48 kHz,
  0.08-cent mean / 0.17-cent max across 28 detune cases, optimized for
  fundamentals at C3 and above.
- **Extended Range:** 1,165 samples / 24.27 ms total processing latency at 48 kHz, 0.08-cent mean /
  0.19-cent max across 40 cases from E2 through C5, with a 70 Hz detector floor.

Ultra and Range measure 0.69% corrected-tone THD. All three paths pass the
qualified 44.1/48 kHz 64-1024 buffer CPU matrix; Extreme measures a 0.370 ms
CPU p95 against a 1.33 ms callback budget at 48 kHz / 64 samples (3.6x headroom),
and Extreme plus four generated harmony voices passes at the 512-sample gate.
The 96 kHz / 64-sample Extreme point remains outside qualification. Exact
graph-note targets, per-object
retune/transition/vibrato, bypass, generated vibrato, and Humanize reach both
engine families. AutoKey is clocked by analysis hops rather than host callbacks, so key
confidence does not change with buffer size. Neural Pitch's guarded fused estimate
now guides the causal planner while the waveform tracker remains responsible for
phase-coherent epoch placement; it passes the qualified 512-sample CPU point.
Real-vocal, phrase-transition and target-DAW stress listening remain required.
The historical 2.00 ms result excludes the current scheduler and does not establish
current plugin monitoring-latency parity. Processing delay also does
not by itself establish subjective parity with a proprietary commercial tuner.

## Build and prove the neural release shape

```bash
./scripts/build_auto_pitch_neural.sh
```

That lane downloads Microsoft's pinned universal ONNX Runtime 1.22.0, verifies
its SHA-256, requires neural code to compile, builds universal Release bundles,
embeds the runtime, removes absolute build-machine rpaths, verifies signatures,
and runs the core plus audio-render smoke tests. The official runtime requires
macOS 13.3, so this neural lane uses that honest deployment floor without
raising the rest of the suite.

The MIT CREPE-tiny pitch model is embedded in every neural build. Its pinned
source, hashes, license, release record, and deterministic converter live in
`plugins/auto-pitch/models/` and `scripts/fetch_crepe_onnx.py`.

Auto Pitch and Sattari Key share the deterministic key-analysis implementation,
confidence gate, and **No Result** semantics, but their evidence needs different
profiles. Auto Pitch's sung-fundamental histogram uses **Temperley**, selected
on the historical real-singer holdout, with a sample-time-based 15-second memory.
Full-mix and sidechain chroma retain **Aarden**; Sattari Key's newer Dynamic
Engine is preserved, not replaced by the older vocal benchmark configuration.
The October 16 candidate separates the vocal and full-mix histories and prevents
the full-mix worker's result from overriding a return to vocal-only analysis.
The vocal histogram now requires at least three pitch classes, each representing
at least 5% of its weighted evidence, before its margin can drive correction.
This conservative evidence floor prevents the reproduced one-note onset false
acceptance; it is not a calibrated accuracy improvement on real songs. OpenClaw's
labelled real-singer and modulation holdouts still need a fresh comparison. See
[`AutoKey readiness evidence`](../../docs/release-evidence/autokey-readiness-2026-10-16/README.md).
The optional neural key models are deliberately quarantined: `keynet_spec`
scored 37.5% exact on its only held-out evaluation versus 85.4% for Aarden.
Low-confidence AutoKey never drives correction or weakens its requested strength.
It falls back to an explicitly selected manual key, or Chromatic when the
default key was never chosen. The choice persists; legacy sessions retain their
manual fallback. A 120 ms target-note hold uses the final fused frame's elapsed
time and resets when the key/scale/note mask changes. MIDI and graph targets take
precedence. This reduces a controlled boundary-vibrato failure but does not
solve wide or irregular real-vocal vibrato. The unproven vibrato-centre
experiment remains excluded. This quarantine does not affect Neural Pitch, whose embedded CREPE
model is fused conservatively with YIN and remains opt-in because it costs more
CPU.

For a complete internal tester build, run
`scripts/package_auto_pitch_neural_tester.sh`. It includes the embedded pitch
model's MIT notice and provenance while keeping optional key models external.

## Validation commands

```bash
cmake --build build/auto-pitch-neural --target AutoPitchCoreContract AutoPitchNoHarm AutoPitchRender AutoPitchBench AutoPitchObjectiveBench
./build/auto-pitch-neural/AutoPitchCoreContract
./build/auto-pitch-neural/AutoPitchCoreContract --render-ui-edit /tmp/auto-pitch-edit.png
./build/auto-pitch-neural/AutoPitchRender --smoke
./build/auto-pitch-neural/AutoPitchRender --hitracktest
./build/auto-pitch-neural/AutoPitchObjectiveBench
ctest --test-dir build/auto-pitch-neural --output-on-failure -R 'AutoPitch(NoHarmFast|Studio)'
```

The four no-harm cases cover state/presets, AutoKey, automation, bypass, layouts,
sample rates, moving curves, measured delay and allocation regressions. The
120-minute-audio soak is separate and is not run by those cases. Keep historical
agent results separate from current executable evidence; see
[`validation/openclaw/README.md`](../../validation/openclaw/README.md).

Release builds pin `SATTARI_AUTOPITCH_PRINT_ENGINE=RUBBERBAND`. This is the
engine covered by the latency, null, golden-render, objective, and listening
evidence. Initialising the optional Signalsmith submodule no longer changes the
audio path. Signalsmith can be selected explicitly for engineering evaluation,
but it must pass the complete qualification set before it can replace the
release engine.

## Truth label

This is ready for structured internal testing, not a sale-ready release. It now
has the core workflows expected of a modern automatic tuner, but equivalence to
Auto-Tune Pro is not claimed: qualified ARA host delivery, AAX/Pro Tools delivery,
advanced curve/line tools, MusicXML/score integration, multi-track editing, and a
licensed proprietary-quality neural corpus remain external or future work. The
release gates are real-vocal listening across voice types, dense polyphonic
stress material, multi-instance/automation sessions in target DAWs, signed and
notarized distribution, and a licensed model delivery decision.

October 16 host testing also found a reproducible render-parity blocker: changing
host callbacks from 512 to 1024 samples changes tuning output, including with
AutoKey off. At a fixed block size the tested realtime/offline flags produce
identical output. Run `scripts/qualify_autopitch_render_parity.py` on cleared
private vocals before claiming bounce parity; see the
[DAW evidence](../../docs/release-evidence/autokey-readiness-2026-10-16/README.md).
Native Logic Creator Studio on the tested Mac did not bind ARA; its arm64-only
executable cannot use the Rosetta configuration required by Apple's published
Logic ARA guidance. Live input and file scans remain the fallback on that host.
