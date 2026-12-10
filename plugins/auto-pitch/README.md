# Sattari Auto Pitch

Flagship automatic tuning plugin for AU, VST3, and Standalone on macOS.

## Current candidate — December 10, 2026

Auto Pitch **0.5.4**, paired with POLY **0.1.4**, carries candidate ID
**20261210.1**, the first build meant for outside alpha testers. See the
[tester guide](../../docs/alpha/TESTER-GUIDE.html) and the
[engineering record](../../docs/tuning-candidate-2026-12-04.md).

Both November candidates remain frozen. Candidate 20261126.2 preserved the tested
audio and passed CPU thresholds in an explicit AudioWorkInterval context, but a
96 kHz/64-sample long run had two wall-duration and three completion misses.
Their cause was not established by the separate passing scheduling diagnostic.
Actual DAW/device, listening and distribution acceptance therefore remain open.

This attempt evaluates one host-position snapshot per callback and avoids
creating/feeding inactive neural processing. Neural correction stays unavailable,
saved settings remain compatible, and YIN stays active. No new performance or
host pass is claimed before final-source tests and exact-bundle evidence.

The retained processing changes below require fresh regression qualification
for this candidate; the historical receipt remains in the immutable RC2 package.

The CPU changes retain the existing STFT size, overlap, analysis timing and
reported latency. The shared harmonic/percussive mask now maintains exact sorted
time windows and slides its sorted frequency window, avoiding repeated copying
and median selection for every bin. Finite magnitudes retain the same median
and smoothing equations; nonfinite magnitudes are sanitized before entering the
history. POLY retains mask history through the maximum 7 kHz tracking band plus
15 bins for the frequency-median neighborhood, regardless of the current High
Tracking setting. Every consumed mask weight keeps the same time/frequency
neighborhood and warm history when controls change; the full FFT and high-band
audio are retained.

POLY's companion mono tracker groups 16 independent YIN lags so the compiler can
vectorize them while retaining each lag's accumulation order. The normal frame
is converted exactly from float to double once into fixed stack storage for the
common loop. Original float tail/remainder expressions and the larger-frame
fallback are preserved. The monophonic correction path keeps its existing
arithmetic. Helper contracts check these changes against their reference
implementations; final bundle CPU and frozen-candidate output comparisons are
still pending.

For active polyphonic correction with whole-source Transpose off, preparation
now establishes the canonical reset state before playback. The first transport
start can reuse that pristine state instead of clearing all engines again inside
a small audio callback. The shortcut requires that eligible mode and the
remembered transpose setting still match. Processing any input (including
stopped monitoring or bypass) or restoring state invalidates the pristine flag.
Subsequent transport discontinuities still clear prior audio and analysis
history. Callback lifecycle, state and exact-bundle comparison checks must
validate this change before qualification.

The local implementation now runs full-mix/polyphonic AutoKey on a fixed audio
sample clock, resets its evidence with transport resets, and falls back to the
main input when the enabled sidechain is silent. POLY has its own polyphonic
defaults and preset presentation while sharing this processor.

Extreme Live now applies the same correction-control grid to both stereo
channels. The follower previously received only the final ratio of each
128-sample processing block, so identical channel inputs could diverge during
correction. Expanded candidate contracts cover stereo equality across all three
Live profiles at 48 kHz and Extreme's control-grid carry at 44.1 kHz, together
with realtime/offline behavior, state recall and restart. Final candidate results
are recorded separately; this change does not qualify arbitrary stereo vocals.

**Neural Pitch correction is unavailable in this candidate.** Its saved setting
is preserved for session compatibility, but both live and offline processing use
YIN and the UI reports that fact. Owned frame snapshots and stream generations
replace the unsafe shared neural input buffer. Neural render parity, CPU and
real-material qualification remain future work; embedding the model/runtime
does not enable an unqualified correction path.

Fixed Transpose-to-Key intervals now use ratio-dependent host latency reporting.
Choose the interval while stopped and restart playback so the host can apply the
new compensation. The new no-harm timing gate requires envelope correlation
at least 0.98 and alignment within 3 ms, plus FIFO safety and delayed-dry bypass
alignment. These candidate checks are pending; continuous transpose automation
and host PDC updates are not declared qualified.

## Current product

Auto Pitch has two intentionally distinct audio paths:

- **Monophonic vocal correction:** YIN detection, per-note scale targeting,
  vibrato/flex controls, formant control,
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

The wrappers now declare MIDI input, restoring the missing VST3 event-input bus
needed by target and harmony controls. The AU explicitly retains its existing
`aufx` type, subtype and manufacturer identity. Named-host MIDI routing, especially
through the retained AU effect type, remains unqualified.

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

The Studio path without whole-source transposition reports 3,301 samples at
48 kHz (68.77 ms) and 3,166 at 44.1 kHz (71.79 ms), including the persistent
128-sample processing scheduler. The older 3,173/3,038-sample values excluded
that scheduler. The final October 16 engine candidate fixed the earlier
long-session FIFO dropout: its 120-minute-audio soak passed with zero missing
samples and zero fail-safe primes. Its callback/restart and native AU API parity
checks also passed. See the [final historical fix evidence](../../docs/release-evidence/autopitch-blocker-fixes-2026-10-16/README.md).
Those results belong to that exact candidate; November 26 changes require fresh
qualification. Unqualified engine rates are resampled internally to 48/96 kHz.
R3/Finer remains a print-quality engine; use Live for monitoring.

Correction enable and host bypass use 10 ms transitions. Host bypass maintains
the delayed dry path, incoming MIDI targets/releases, and the running engine,
so re-engagement cannot replay a stale pipeline. It therefore does not save
the engine's processing cost. Fixed-interval transpose timing is now an explicit
acceptance gate instead of an excluded diagnostic; current results are pending.

Adaptive 128-sample ratio interpolation keeps note-transition timing within
5.3 ms across 64–1024-sample host buffers without taxing stationary notes. The
experimental legacy PSOLA path remains serialized for old-session compatibility
but is not selectable. Live Mode now offers three explicit, fully prepared paths
instead of hiding latency/quality/range tradeoffs:

- **Extreme:** 224 samples / **4.67 ms** plugin latency at 48 kHz, including the
  scheduler. Its 96-sample / 2.00 ms engine delay is not the complete plugin delay.
  Its
  causal pitch-synchronous renderer reuses only completed waveform cycles,
  correlates epochs, crossfades cycle updates, and anti-aliases upward shifts.
  Historical engine tests measured 1.97-cent mean / 6.04-cent max error across 40 detune cases from
  E2 through C5,
  0.19% corrected-tone THD and 0.11% alias proxy. A dual-range causal detector
  reaches voiced state in 24 ms and a useful >=50-cent correction in 28 ms on
  the clean-onset contract while preserving the 70 Hz full-range detector.
- **Ultra Quality C3+:** 699 samples / **14.56 ms** plugin latency at 48 kHz.
  Historical engine tests measured 0.08-cent mean / 0.17-cent max across 28 detune cases, optimized for
  fundamentals at C3 and above.
- **Extended Range:** 1,165 samples / **24.27 ms** plugin latency at 48 kHz.
  Historical engine tests measured 0.08-cent mean / 0.19-cent max across 40 cases
  from E2 through C5, with a 70 Hz detector floor.

The historical Ultra and Range measurements were 0.69% corrected-tone THD. The
earlier three-engine 44.1/48 kHz 64-1024 buffer CPU matrix passed; Extreme measured a 0.370 ms
CPU p95 against a 1.33 ms callback budget at 48 kHz / 64 samples (3.6x headroom),
and Extreme plus four generated harmony voices passed at the 512-sample gate.
The 96 kHz / 64-sample Extreme point remains outside qualification. Exact
graph-note targets, per-object
retune/transition/vibrato, bypass, generated vibrato, and Humanize reach both
engine families. AutoKey is clocked by analysis hops rather than host callbacks, so key
confidence is driven by audio time. These older metrics do not approve the
November 26 candidate's CPU matrix or monitoring performance. Neural correction
is excluded. Real-vocal, phrase-transition and target-DAW stress listening remain
required; no proprietary commercial-tuner parity claim is made.

## Build the runtime-enabled candidate

```bash
./scripts/build_auto_pitch_neural.sh
```

That lane downloads Microsoft's pinned universal ONNX Runtime 1.22.0, verifies
its SHA-256, requires neural code to compile, builds universal Release bundles,
embeds the runtime, removes absolute build-machine rpaths, verifies signatures,
and runs the core plus audio-render smoke tests. The official runtime requires
macOS 13.3, so this neural lane uses that honest deployment floor without
raising the rest of the suite.

The MIT CREPE-tiny pitch model is embedded in every runtime-enabled build. Its pinned
source, hashes, license, release record, and deterministic converter live in
`plugins/auto-pitch/models/` and `scripts/fetch_crepe_onnx.py`. Neural correction
remains unavailable in candidate 20261210.1 despite those embedded assets.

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
experiment remains excluded. Neural Pitch is separately excluded from correction
in the current candidate until its determinism, CPU and sound are qualified.

For the paired November 26 candidate, use
[`scripts/freeze_tuning_candidate.py`](../../scripts/freeze_tuning_candidate.py)
and the linked workflow. It captures dirty/untracked source and exact tested
artifacts, including the embedded model's notice and provenance. The older
single-product tester script is not this candidate's freeze workflow.

## Validation commands

```bash
cmake --build build/auto-pitch-neural --target AutoPitchCoreContract AutoPitchNoHarm AutoPitchRender AutoPitchBench AutoPitchObjectiveBench
./build/auto-pitch-neural/AutoPitchCoreContract
./build/auto-pitch-neural/AutoPitchCoreContract --render-ui-edit /tmp/auto-pitch-edit.png
./build/auto-pitch-neural/AutoPitchRender --smoke
./build/auto-pitch-neural/AutoPitchRender --hitracktest
./build/auto-pitch-neural/AutoPitchObjectiveBench
./build/auto-pitch-neural/AutoPitchNoHarm --check 11
ctest --test-dir build/auto-pitch-neural --output-on-failure -R 'AutoPitch(NoHarmFast|Studio)'
```

The no-harm cases cover state/presets, AutoKey, automation, bypass, layouts,
sample rates, moving curves, measured delay and allocation regressions. The
120-minute-audio soak is separate and is not run by those cases. Keep historical
agent results separate from current executable evidence; see
[`validation/openclaw/README.md`](../../validation/openclaw/README.md).

Release builds pin `SATTARI_AUTOPITCH_PRINT_ENGINE=RUBBERBAND`. This is the
engine used by the historical latency, null, golden-render and objective checks
and prepared listening renders. Initialising the optional Signalsmith submodule no longer changes the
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
notarized distribution, clean installation, and matching source/dependency notices.

Earlier October 16 callback and Logic failures belong to superseded builds.
The final October 16 native AU API and callback-parity checks passed, but its
actual Logic bounce retest was never completed. Run
`scripts/qualify_autopitch_render_parity.py` on cleared private vocals and repeat
named-DAW checks on the exact current candidate before claiming bounce parity.
Fresh level-matched human listening, Logic acceptance, physical-device stress
and clean installation remain open; synthetic passes cannot replace them.
Native Logic Creator Studio on the tested Mac did not bind ARA; its arm64-only
executable cannot use the Rosetta configuration required by Apple's published
Logic ARA guidance. Live input and file scans remain the fallback on that host.
